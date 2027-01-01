#include "vehicles.hpp"
#include "native_call.hpp"
#include "player.hpp"
#include "script_dispatch.hpp"
#include "seh_guard.hpp"
#include "wallet.hpp"
#include "weapons.hpp"
#include "vehicles_data.inc"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace mm::vehicles {
namespace {

// Verified GTA VI 1.0.2.1 RVAs
constexpr uintptr_t kInfoRva                = 0x0AB56E38u; // local player physical entity pointer
constexpr uintptr_t kVehiclePoolPtrRva      = 0x0ABBE8C8u; // RawVehiclePool*
constexpr uintptr_t kRadioMgrRva            = 0x0AB5CDF8u; // radio manager -> +0xF90 = player's current vehicle*
constexpr uintptr_t kRadioVtableRva         = 0x061DA110u;
constexpr size_t    kRadioPlayerVehOff      = 0xF90;

constexpr uintptr_t kEntityCoordsRva        = 0x003501B0u; // void (entity*, Vec4* out, uint8 alive)
constexpr uintptr_t kEntityHeadingRva       = 0x02084FA0u; // float (entity*) -> radians [0, 2*pi)
constexpr uintptr_t kVehicleCreateSubmitRva = 0x04ABE250u; // uint32 (VehicleCreateRequest*, void* cbs, int* out_status)

// Direct CVehicleModComponent, Powertrain & Preset RVAs
constexpr uintptr_t kModCompC1ERva          = 0x04E68150u; // CVehicleModComponent* (uint32 ecs_handle)
constexpr uintptr_t kPartGetRva             = 0x01244DC0u; // void (uint32* out_item, uint32 ecs_handle, uint32 slot_hash)
constexpr uintptr_t kSlotListRva            = 0x03816DB0u; // void (uint32 ecs_handle, GameList* out)
constexpr uintptr_t kSlotPartsRva           = 0x03817190u; // void (uint32 ecs_handle, uint32 slot_hash, GameList* out)
constexpr uintptr_t kRemovePartOnCompRva    = 0x03D1E200u; // void (CVehicleModComponent*, uint32 item_or_slot, uint8 flag)
constexpr uintptr_t kFitPartOnCompRva       = 0x03D1E490u; // void (CVehicleModComponent*, uint32 item_hash)
constexpr uintptr_t kAddPartRva             = 0x03D1E560u; // void (CVehicleModComponent*, item_def*, uint32 flag, uint8 b)
constexpr uintptr_t kPowertrainCompC12Rva   = 0x050572A0u; // CVehicleECS_C12* (uint32 ecs_handle) -> +0xA4 level, +0xA8 cap
constexpr uintptr_t kPossiblePresetsRva     = 0x03816A40u; // void (uint32 ecs_handle, GameList* out)
constexpr uintptr_t kApplyPresetRva         = 0x03815BE0u; // void (uint64 entity, uint32 zero0, uint32 preset_hash, uint32 zero1)
constexpr uintptr_t kVehicleFixRva          = 0x01D1B1C0u; // void (uint64 entity) — SET_VEHICLE_FIXED
constexpr uintptr_t kDirtCompRva            = 0x04EC8C40u; // uint64 (uint32 ecs_handle)
constexpr uintptr_t kSetDirtRva             = 0x00967B90u; // void (uint64 dirt_comp, float level, u32, u32, u8, u64)
constexpr uintptr_t kListFreeRva            = 0x04D9C130u; // void (void* data)

// Verified 1.0.2.1 native wrapper RVAs for vehicle stats, durability, physics & seatbelt
constexpr uintptr_t kNatPlayerPedIdRva       = 0x04504480u; // PLAYER_PED_ID() -> ScriptEntity
constexpr uintptr_t kNatGetVehPedUsingRva    = 0x04BF5050u; // GET_VEHICLE_PED_IS_IN(ped, includeLast) -> ScriptEntity
constexpr uintptr_t kNatSetEntityInvincRva   = 0x03C14370u; // SET_ENTITY_INVINCIBLE(ent, bool)
constexpr uintptr_t kNatSetEntityCanDmgRva   = 0x03C13310u; // SET_ENTITY_CAN_BE_DAMAGED(ent, bool)
constexpr uintptr_t kNatSetVehStrongRva      = 0x04A949C0u; // SET_VEHICLE_STRONG(veh, bool)
constexpr uintptr_t kNatSetVehStrongAxlesRva = 0x04A936C0u; // SET_VEHICLE_HAS_STRONG_AXLES(veh, bool)
constexpr uintptr_t kNatSetVehTyresBurstRva  = 0x04A94D40u; // SET_VEHICLE_TYRES_CAN_BURST(veh, bool)
constexpr uintptr_t kNatSetVehCheatPowerRva  = 0x04A92630u; // SET_VEHICLE_CHEAT_POWER_INCREASE(veh, float)
constexpr uintptr_t kNatModifyVehTopSpeedRva = 0x04A8BE20u; // MODIFY_VEHICLE_TOP_SPEED(veh, float)
constexpr uintptr_t kNatSetVehDirtLevelRva   = 0x04A92AA0u; // SET_VEHICLE_DIRT_LEVEL(veh, float)
constexpr uintptr_t kNatSetVehGravityRva     = 0x04A934E0u; // SET_VEHICLE_GRAVITY(veh, bool)
constexpr uintptr_t kNatSetVehOnGroundRva    = 0x04A94020u; // SET_VEHICLE_ON_GROUND_PROPERLY(veh, bool, int, bool)
constexpr uintptr_t kNatSetPedKnockedOffRva  = 0x04BF8DA0u; // SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(ped, int)
constexpr uintptr_t kNatSetPedConfigFlagRva  = 0x04BD8670u; // SET_PED_CONFIG_FLAG(ped, int, bool)

constexpr size_t    kNitrousLevelOff        = 0xA4;
constexpr size_t    kNitrousCapOff          = 0xA8;
constexpr uint32_t  kBoostSlotHash          = 0xCF237743u; // BOOST slot
constexpr uint32_t  kNitrousBasicItem       = 0x587B20F4u; // NITROUS_BOOST_BASIC

// Shop full-kit package slots (official Rockstar class-specialized auto shop builds)
constexpr uint32_t  kProBuildsSlotHash      = 0x46E7A30Fu; // Pro Builds (Racing/Off-Road/Classic/Muscle/Retro Builds)
constexpr uint32_t  kStylingSlotHash        = 0x11AF89BAu; // Styling packages
constexpr uint32_t  kAeroSlotHash           = 0xF6A0EA1Cu; // Aero packages

// Tracker slot & all known tracker item hashes
constexpr uint32_t kTrackerSlotHash = 0x8C570222u;
constexpr uint32_t kTrackerItems[] = {
    0x8BC8BE8Du, // basic_tracker
    0x3A402C7Eu, // integrated_tracker
    0xBCD8A25Fu, // advanced_tracker
    0x6CFDDD3Eu, // military_tracker
    0x2147F71Cu, // fifth tracker item
};

// Known police-kit presets that omit the plain body mesh (Stockade / Tempesta)
constexpr uint32_t kBodylessPresets[] = {
    0x526BC3A0u,
    0x6459677Bu,
    0x691E2C3Bu,
};

// 15 PURE under-the-hood mechanical performance slots — ZERO exterior cosmetic changes!
// Strictly excludes Suspension (ride height), Weight (carbon hood/rollcage), Drivetrain
// (chassis swap), Air Intakes (hood scoops), Performance Exhaust (tips), Race Prep & Pro Builds.
constexpr uint32_t kPureMechanicalSlots[] = {
    0x1324C9DAu, // Engine
    0x3A25339Au, // Brakes
    0x03BC4FB4u, // Transmission
    0xFB1F80FFu, // Engine Tune
    0xDA2AA669u, // Induction
    0x235E97C9u, // Air Filter
    0x3BE36A74u, // Camshafts
    0x21637767u, // Cooling
    0x895FE9CBu, // Cylinder Head
    0x8A9ADBB6u, // Exhaust Manifold
    0x53964537u, // Fuel System
    0x6D5207FAu, // Ignition
    0x845694EEu, // Intake Manifold
    0x2B3E2378u, // Pistons
    0xEFF9F698u, // Valves
};

struct Sig {
    const char* name;
    uint32_t rva;
    uint8_t bytes[12];
};

constexpr Sig kVehCoreSigs[] = {
    {"kEntityCoordsRva",        uint32_t(kEntityCoordsRva),        {0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x48, 0x89, 0xD6, 0x44, 0x89, 0xC2}},
    {"kEntityHeadingRva",       uint32_t(kEntityHeadingRva),       {0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x3D, 0x31, 0xD2, 0xE8}},
    {"kVehicleCreateSubmitRva", uint32_t(kVehicleCreateSubmitRva), {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x68, 0x08, 0x00, 0x00}},
};

constexpr Sig kVehModSigs[] = {
    {"kModCompC1ERva",          uint32_t(kModCompC1ERva),          {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x04, 0x00}},
    {"kPartGetRva",             uint32_t(kPartGetRva),             {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48}},
    {"kSlotListRva",            uint32_t(kSlotListRva),            {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kSlotPartsRva",           uint32_t(kSlotPartsRva),           {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kRemovePartOnCompRva",    uint32_t(kRemovePartOnCompRva),    {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x68}},
    {"kFitPartOnCompRva",       uint32_t(kFitPartOnCompRva),       {0x56, 0x57, 0x48, 0x8B, 0x05, 0x1F, 0x5A, 0xE6, 0x06, 0x48, 0x85, 0xC0}},
    {"kAddPartRva",             uint32_t(kAddPartRva),             {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kPowertrainCompC12Rva",   uint32_t(kPowertrainCompC12Rva),   {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x04, 0x00}},
    {"kPossiblePresetsRva",     uint32_t(kPossiblePresetsRva),     {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD6, 0xE8, 0x03, 0x17, 0x65}},
    {"kApplyPresetRva",         uint32_t(kApplyPresetRva),         {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kVehicleFixRva",           uint32_t(kVehicleFixRva),           {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0x8B, 0x89, 0x9C, 0x00}},
    {"kDirtCompRva",             uint32_t(kDirtCompRva),             {0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x04, 0x00}},
    {"kSetDirtRva",              uint32_t(kSetDirtRva),              {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x29}},
    {"kNatPlayerPedIdRva",       uint32_t(kNatPlayerPedIdRva),       {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48}},
    {"kNatGetVehPedUsingRva",    uint32_t(kNatGetVehPedUsingRva),    {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetEntityInvincRva",   uint32_t(kNatSetEntityInvincRva),   {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetEntityCanDmgRva",   uint32_t(kNatSetEntityCanDmgRva),   {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehStrongRva",      uint32_t(kNatSetVehStrongRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehStrongAxlesRva", uint32_t(kNatSetVehStrongAxlesRva), {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehTyresBurstRva",  uint32_t(kNatSetVehTyresBurstRva),  {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehCheatPowerRva",  uint32_t(kNatSetVehCheatPowerRva),  {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatModifyVehTopSpeedRva", uint32_t(kNatModifyVehTopSpeedRva), {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehDirtLevelRva",   uint32_t(kNatSetVehDirtLevelRva),   {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehGravityRva",     uint32_t(kNatSetVehGravityRva),     {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetVehOnGroundRva",    uint32_t(kNatSetVehOnGroundRva),    {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetPedKnockedOffRva",  uint32_t(kNatSetPedKnockedOffRva),  {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatSetPedConfigFlagRva",  uint32_t(kNatSetPedConfigFlagRva),  {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
};

struct alignas(16) Vec4 {
    float x, y, z, w;
};
static_assert(sizeof(Vec4) == 16);

struct alignas(16) VehicleCreateRequest {
    uint64_t model;
    uint32_t random_type;
    uint32_t reserved0;
    void*    variation;
    uint32_t variation_hash;
    int32_t  region;
    Vec4     position;
    float    heading;
    float    ground_offset;
    uint8_t  flags[0x18];
    float    tuning;
    float    placement_radius;
    uint64_t reserved1;
    uint32_t mod_capacity;
    uint32_t mod_count;
    uint32_t* mods;
    uint32_t inline_mods[9];
    uint32_t reserved2[3];
    Vec4     rotation;
    uint32_t script_hash;
    int32_t  source_index;
    float    extra_tuning;
    uint32_t reserved3;
};
static_assert(sizeof(VehicleCreateRequest) == 0xC0);

struct RawVehiclePool {
    uintptr_t storage;
    uint32_t  stride;
    uint32_t  capacity;
    uint32_t  used;
    uint32_t  reserved;
    uintptr_t pages;
    uint64_t  free_head;
    uintptr_t slots;
    uint32_t  mask;
    uint32_t  padding;
};
static_assert(sizeof(RawVehiclePool) == 0x38);

struct GameList {
    uint32_t capacity;
    uint32_t count;
    uint64_t data;
    uint64_t spare[2];
};

using EntityCoordsFn        = void(__fastcall*)(uint64_t entity, Vec4* out_world_pos, uint8_t alive);
using EntityHeadingFn       = float(__fastcall*)(uint64_t entity);
using VehicleCreateSubmitFn = uint32_t(__fastcall*)(VehicleCreateRequest* req, const void* empty_cbs, int* out_status);
using ModCompFn             = uint64_t(__fastcall*)(uint32_t ecs);
using PartGetFn             = void(__fastcall*)(uint32_t* out_item, uint32_t ecs, uint32_t slot);
using SlotListFn            = void(__fastcall*)(uint32_t ecs, GameList* out);
using SlotPartsFn           = void(__fastcall*)(uint32_t ecs, uint32_t slot, GameList* out);
using RemovePartOnCompFn    = void(__fastcall*)(uint64_t comp, uint32_t item_or_slot, uint8_t flag);
using FitPartOnCompFn       = void(__fastcall*)(uint64_t comp, uint32_t item_hash);
using AddPartOnCompFn       = void(__fastcall*)(uint64_t comp, uint64_t def, uint32_t flag, uint8_t b);
using PossiblePresetsFn     = void(__fastcall*)(uint32_t ecs, GameList* out);
using ApplyPresetFn         = void(__fastcall*)(uint64_t entity, uint32_t zero0, uint32_t preset_hash, uint32_t zero1);
using VehicleFixFn          = void(__fastcall*)(uint64_t entity);
using SetDirtFn             = void(__fastcall*)(uint64_t dirt_comp, float level, uint32_t a3, uint32_t a4, uint8_t a5, uint64_t a6);
using ListFreeFn            = void(__fastcall*)(uint64_t data);

struct KitChoice {
    uint32_t    hash = 0;
    uint32_t    slot = 0;
    bool        is_preset = false;
    const char* kind = "Shop Kit";
};

struct KitCycleState {
    uint32_t ecs = 0;
    std::vector<KitChoice> kits;
    int index = -1;
};

std::atomic<uintptr_t> g_base{0};
std::atomic<bool> g_bound{false};
std::atomic<bool> g_mods_ok{false};
KitCycleState g_kit_cycle{};
std::unordered_map<std::string, int> g_spawn_preset_turn;

// Active vehicle toggles & stats (maintained on script thread only while active — 0% idle CPU)
std::atomic<bool> g_veh_god_mode{false};
std::atomic<bool> g_bulletproof_tires{false};
std::atomic<bool> g_inf_nitrous{false};
std::atomic<bool> g_auto_repair{false};
std::atomic<bool> g_seatbelt{false};
std::atomic<bool> g_zero_gravity{false};
std::atomic<int>  g_power_boost_idx{0};
std::atomic<int>  g_top_speed_idx{0};
std::atomic<int>  g_dirt_level_idx{0};

ULONGLONG g_last_veh_maint_ms = 0;
ULONGLONG g_last_nos_tick_ms  = 0;
ULONGLONG g_last_rep_tick_ms  = 0;
nat::ScriptEntity g_last_tuned_veh{};

struct StockPart {
    uint32_t hash = 0;
    uint64_t def  = 0;
};

struct StockSnapshot {
    uint32_t ecs = 0;
    std::vector<StockPart> parts;
};

std::vector<StockSnapshot> g_stock_snaps;

void refresh_veh_tick_need() {
    dispatch::set_tick_active(player::needs_script_tick() || needs_script_tick() || weapons::needs_script_tick());
}

nat::ScriptEntity nat_player_ped(uintptr_t base) {
    return nat::invoke_entity(base, kNatPlayerPedIdRva);
}

nat::ScriptEntity nat_active_vehicle(uintptr_t base, bool include_last) {
    auto ped = nat_player_ped(base);
    if (!ped.valid()) return {};
    nat::NativeArgs a;
    a.push_entity(ped);
    a.push_bool(false);
    auto veh = nat::invoke_entity(base, kNatGetVehPedUsingRva, a);
    if (veh.valid() || !include_last) return veh;
    nat::NativeArgs b;
    b.push_entity(ped);
    b.push_bool(true);
    return nat::invoke_entity(base, kNatGetVehPedUsingRva, b);
}

void apply_god_to_veh(uintptr_t base, const nat::ScriptEntity& veh, bool on) {
    if (!veh.valid()) return;
    { nat::NativeArgs a; a.push_entity(veh); a.push_bool(on);  nat::invoke_void(base, kNatSetEntityInvincRva, a); }
    { nat::NativeArgs a; a.push_entity(veh); a.push_bool(!on); nat::invoke_void(base, kNatSetEntityCanDmgRva, a); }
    { nat::NativeArgs a; a.push_entity(veh); a.push_bool(on);  nat::invoke_void(base, kNatSetVehStrongRva, a); }
    { nat::NativeArgs a; a.push_entity(veh); a.push_bool(on);  nat::invoke_void(base, kNatSetVehStrongAxlesRva, a); }
}

void apply_bp_tires_to_veh(uintptr_t base, const nat::ScriptEntity& veh, bool on) {
    if (!veh.valid()) return;
    nat::NativeArgs a;
    a.push_entity(veh);
    a.push_bool(!on);
    nat::invoke_void(base, kNatSetVehTyresBurstRva, a);
}

void apply_seatbelt_to_ped(uintptr_t base, const nat::ScriptEntity& ped, bool on) {
    if (!ped.valid()) return;
    // Flag 32 = CPED_CONFIG_FLAG_WillFlyThroughWindscreen (false = stay buckled in)
    { nat::NativeArgs a; a.push_entity(ped); a.push_i32(32); a.push_bool(!on); nat::invoke_void(base, kNatSetPedConfigFlagRva, a); }
    { nat::NativeArgs a; a.push_entity(ped); a.push_i32(on ? 1 : 0); nat::invoke_void(base, kNatSetPedKnockedOffRva, a); }
}

void apply_power_to_veh(uintptr_t base, const nat::ScriptEntity& veh, float mult) {
    if (!veh.valid()) return;
    // GTA VI adds the cheat value to 1.0 (0.0f = stock 1.0x, 1.0f = 2.0x, 4.0f = 5.0x)
    nat::NativeArgs a;
    a.push_entity(veh);
    a.push_f32(std::max(0.0f, mult - 1.0f));
    nat::invoke_void(base, kNatSetVehCheatPowerRva, a);
}

void apply_top_speed_to_veh(uintptr_t base, const nat::ScriptEntity& veh, float pct) {
    if (!veh.valid()) return;
    nat::NativeArgs a;
    a.push_entity(veh);
    a.push_f32(pct);
    nat::invoke_void(base, kNatModifyVehTopSpeedRva, a);
}

void apply_gravity_to_veh(uintptr_t base, const nat::ScriptEntity& veh, bool zero_g) {
    if (!veh.valid()) return;
    nat::NativeArgs a;
    a.push_entity(veh);
    a.push_bool(!zero_g);
    nat::invoke_void(base, kNatSetVehGravityRva, a);
}

bool pointer_like(uint64_t p) { return p >= 0x10000ULL && (p >> 47) == 0; }

bool get_seated_veh_ptr_and_ecs(uintptr_t base, uintptr_t& ent_out, uint32_t& ecs_out) {
    ent_out = 0; ecs_out = 0;
    uintptr_t radio = 0, vt = 0, cur_veh = 0;
    if (!wallet::peek_memory(base + kRadioMgrRva, &radio, 8) || !pointer_like(radio)) return false;
    if (!wallet::peek_memory(radio, &vt, 8) || vt != base + kRadioVtableRva) return false;
    if (!wallet::peek_memory(radio + kRadioPlayerVehOff, &cur_veh, 8) || !pointer_like(cur_veh)) return false;
    uint32_t ecs = 0;
    if (!wallet::peek_memory(cur_veh + 0x9Cu, &ecs, 4) || ecs == 0) return false;
    ent_out = cur_veh;
    ecs_out = ecs;
    return true;
}

bool is_large_category(const std::string& cat) {
    std::string c = to_lower_ascii(cat);
    return c.find("plane") != std::string::npos ||
           c.find("heli") != std::string::npos ||
           c.find("boat") != std::string::npos ||
           c.find("trailer") != std::string::npos ||
           c.find("train") != std::string::npos ||
           c.find("industrial") != std::string::npos ||
           c.find("military") != std::string::npos ||
           c.find("bus") != std::string::npos;
}

bool is_tracker_item(uint32_t h) {
    if (h == kTrackerSlotHash) return true;
    for (uint32_t t : kTrackerItems) {
        if (h == t) return true;
    }
    return false;
}

bool is_bodyless_preset(uint32_t h) {
    for (uint32_t b : kBodylessPresets) {
        if (h == b) return true;
    }
    return false;
}

// Fast single-VirtualQuery region cache so an on-foot pool scan does ~1 VirtualQuery
// instead of thousands.
struct RegionCheck {
    uintptr_t base = 0;
    uintptr_t end  = 0;

    bool readable_span(uintptr_t addr, size_t n) {
        if (addr < 0x10000u || addr + n < addr) return false;
        if (addr >= base && addr + n <= end) return true;
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mi, sizeof(mi))) return false;
        if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
        constexpr DWORD kReadMask = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                    PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (!(mi.Protect & kReadMask)) return false;
        uintptr_t rbase = reinterpret_cast<uintptr_t>(mi.BaseAddress);
        uintptr_t rend  = rbase + mi.RegionSize;
        if (addr + n > rend) return false;
        base = rbase;
        end  = rend;
        return true;
    }

    template <typename T>
    bool read(uintptr_t addr, T& out) {
        if (addr >= base && addr + sizeof(T) <= end) {
            std::memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
            return true;
        }
        if (readable_span(addr, sizeof(T))) {
            std::memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
            return true;
        }
        return wallet::peek_memory(addr, &out, sizeof(T));
    }
};

bool read_raw_vehicle_pool(uintptr_t base, RawVehiclePool& out) {
    uintptr_t pool_ptr = 0;
    if (!wallet::peek_memory(base + kVehiclePoolPtrRva, &pool_ptr, sizeof(pool_ptr)) || !pointer_like(pool_ptr)) {
        return false;
    }
    if (!wallet::peek_memory(pool_ptr, &out, sizeof(out))) return false;
    return pointer_like(out.storage) && pointer_like(out.slots) &&
           out.stride == 0x100u && out.capacity > 0 && out.capacity <= 16384u && out.mask == 0x1FFFFu;
}

bool guarded_entity_coords(uintptr_t base, uint64_t entity, Vec4& out) {
    out = {};
    if (!pointer_like(entity)) return false;
    bool got = false;
    seh::run_guarded([&] {
        alignas(16) Vec4 p{};
        reinterpret_cast<EntityCoordsFn>(base + kEntityCoordsRva)(entity, &p, 0);
        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
            out = p;
            got = true;
        }
    });
    return got;
}

bool read_player_pose(uintptr_t base, Vec4& pos_out, float& heading_out) {
    pos_out = {};
    heading_out = 0.0f;
    bool got = false;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        const uint64_t entity = *reinterpret_cast<const uint64_t*>(base + kInfoRva);
        if (!entity) return;
        alignas(16) Vec4 p{};
        reinterpret_cast<EntityCoordsFn>(base + kEntityCoordsRva)(entity, &p, 0);
        float h = reinterpret_cast<EntityHeadingFn>(base + kEntityHeadingRva)(entity);
        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(h)) {
            pos_out = p;
            heading_out = h;
            got = true;
        }
    }, &code);
    if (!ok) {
        Logger::write("vehicles: read_player_pose faulted (0x%08lX)", code);
        return false;
    }
    return got;
}

uint64_t guarded_mod_comp(uintptr_t base, uint32_t ecs) {
    uint64_t comp = 0;
    seh::run_guarded([&] {
        comp = reinterpret_cast<ModCompFn>(base + kModCompC1ERva)(ecs);
    });
    return pointer_like(comp) ? comp : 0;
}

uint64_t guarded_powertrain_comp(uintptr_t base, uint32_t ecs) {
    uint64_t pt = 0;
    seh::run_guarded([&] {
        pt = reinterpret_cast<ModCompFn>(base + kPowertrainCompC12Rva)(ecs);
    });
    return pointer_like(pt) ? pt : 0;
}

uint32_t guarded_part_get(uintptr_t base, uint32_t ecs, uint32_t slot) {
    uint32_t item = 0;
    seh::run_guarded([&] {
        reinterpret_cast<PartGetFn>(base + kPartGetRva)(&item, ecs, slot);
    });
    return item;
}

enum class ListKind { Slots, SlotParts, PossiblePresets };

bool guarded_read_list(uintptr_t base, uint32_t ecs, uint32_t slot, ListKind kind, std::vector<uint32_t>& out) {
    out.clear();
    uint32_t buf[512]{};
    int copied = -1;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        GameList gl{};
        if (kind == ListKind::Slots) {
            reinterpret_cast<SlotListFn>(base + kSlotListRva)(ecs, &gl);
        } else if (kind == ListKind::SlotParts) {
            reinterpret_cast<SlotPartsFn>(base + kSlotPartsRva)(ecs, slot, &gl);
        } else {
            reinterpret_cast<PossiblePresetsFn>(base + kPossiblePresetsRva)(ecs, &gl);
        }
        int n = 0;
        if (gl.count > 0 && pointer_like(gl.data)) {
            n = static_cast<int>(std::min<uint32_t>(gl.count, 512u));
            const auto* src = reinterpret_cast<const uint32_t*>(gl.data);
            for (int i = 0; i < n; ++i) buf[i] = src[i];
        }
        if (pointer_like(gl.data)) {
            reinterpret_cast<ListFreeFn>(base + kListFreeRva)(gl.data);
        }
        copied = n;
    }, &code);
    if (!ok || copied < 0) {
        Logger::write("vehicles: read_list(kind=%d, slot=0x%08X) failed code=0x%08lX",
                      static_cast<int>(kind), slot, code);
        return false;
    }
    out.assign(buf, buf + copied);
    return true;
}

bool guarded_remove_part_on_comp(uintptr_t base, uint64_t comp, uint32_t hash) {
    if (!pointer_like(comp)) return false;
    return seh::run_guarded([&] {
        reinterpret_cast<RemovePartOnCompFn>(base + kRemovePartOnCompRva)(comp, hash, 0);
    });
}

bool guarded_fit_part_on_comp(uintptr_t base, uint64_t comp, uint32_t item_hash) {
    if (!pointer_like(comp) || item_hash == 0) return false;
    return seh::run_guarded([&] {
        reinterpret_cast<FitPartOnCompFn>(base + kFitPartOnCompRva)(comp, item_hash);
    });
}

bool guarded_add_part_on_comp(uintptr_t base, uint64_t comp, uint64_t def) {
    if (!pointer_like(comp) || !pointer_like(def)) return false;
    return seh::run_guarded([&] {
        reinterpret_cast<AddPartOnCompFn>(base + kAddPartRva)(comp, def, 0u, 1u);
    });
}

bool read_fitted_parts(uint64_t comp, std::vector<StockPart>& out) {
    out.clear();
    if (!pointer_like(comp)) return false;
    StockPart buf[512]{};
    int count = -1;
    seh::run_guarded([&] {
        uint32_t n = *reinterpret_cast<const uint32_t*>(comp + 0x304);
        uint64_t arr = *reinterpret_cast<const uint64_t*>(comp + 0x308);
        if (n > 512u || (n > 0 && !pointer_like(arr))) return;
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t d = reinterpret_cast<const uint64_t*>(arr)[i];
            if (!pointer_like(d)) return;
            uint32_t h = *reinterpret_cast<const uint32_t*>(d + 0x20);
            buf[i] = {h, d};
        }
        count = static_cast<int>(n);
    });
    if (count < 0) return false;
    out.assign(buf, buf + count);
    return true;
}

void capture_stock_snapshot(uintptr_t base, uint32_t ecs) {
    for (const auto& s : g_stock_snaps) {
        if (s.ecs == ecs) return;
    }
    uint64_t comp = guarded_mod_comp(base, ecs);
    if (!comp) return;
    StockSnapshot snap{};
    snap.ecs = ecs;
    if (!read_fitted_parts(comp, snap.parts) || snap.parts.empty()) return;
    if (g_stock_snaps.size() >= 8) g_stock_snaps.erase(g_stock_snaps.begin());
    g_stock_snaps.push_back(std::move(snap));
    Logger::write("vehicles: captured factory stock snapshot for ecs=0x%X (%zu parts)", ecs, g_stock_snaps.back().parts.size());
}

bool guarded_apply_preset(uintptr_t base, uint64_t entity, uint32_t preset_hash) {
    if (!pointer_like(entity) || preset_hash == 0) return false;
    return seh::run_guarded([&] {
        reinterpret_cast<ApplyPresetFn>(base + kApplyPresetRva)(entity, 0u, preset_hash, 0u);
    });
}

bool guarded_fix_and_wash(uintptr_t base, uint64_t entity, uint32_t ecs) {
    if (!pointer_like(entity)) return false;
    bool fixed = seh::run_guarded([&] {
        reinterpret_cast<VehicleFixFn>(base + kVehicleFixRva)(entity);
    });
    if (fixed && ecs != 0) {
        seh::run_guarded([&] {
            uint64_t dc = reinterpret_cast<ModCompFn>(base + kDirtCompRva)(ecs);
            if (pointer_like(dc)) {
                reinterpret_cast<SetDirtFn>(base + kSetDirtRva)(dc, 0.0f, 0u, 0u, 1u, 0ULL);
            }
        });
    }
    return fixed;
}

// Fast 1-read diff against a pre-spawn RawVehiclePool.slots snapshot (only used for the
// 34 Police/Service/Special preset vehicles — zero overhead for normal vehicles).
bool find_newly_spawned_near(uintptr_t base, const RawVehiclePool& before_raw,
                             const std::vector<uint32_t>& before_slots,
                             float tx, float ty, float tz,
                             uintptr_t& ent_out, uint32_t& ecs_out) {
    RawVehiclePool raw{};
    if (!read_raw_vehicle_pool(base, raw)) return false;
    if (raw.capacity != before_raw.capacity || raw.storage != before_raw.storage) return false;

    std::vector<uint32_t> after(raw.capacity);
    if (!wallet::peek_memory(raw.slots, after.data(), after.size() * sizeof(uint32_t))) return false;

    RegionCheck rc{};
    float best_d2 = 22.0f * 22.0f;
    uintptr_t best_ent = 0;
    uint32_t best_ecs = 0;

    for (size_t i = 0; i < after.size(); ++i) {
        // Verified at 0x140008C4C (andn r9d, slots[i], raw.mask; jne null):
        // occupied slots have (slots[i] & raw.mask) == raw.mask; free slots hold a free-list index.
        if ((after[i] & raw.mask) != raw.mask) continue;
        if (after[i] == before_slots[i]) continue; // inspect ONLY newly allocated slot(s)

        uintptr_t ent = raw.storage + i * raw.stride;
        uint8_t etype = 0;
        uint32_t ecs = 0;
        if (!rc.read(ent + 0x30u, etype) || etype != 2u) continue;
        if (!rc.read(ent + 0x9Cu, ecs) || ecs == 0) continue;

        Vec4 p{};
        if (!guarded_entity_coords(base, ent, p)) continue;
        float dx = p.x - tx, dy = p.y - ty, dz = p.z - tz;
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < best_d2 && guarded_mod_comp(base, ecs) != 0) {
            best_d2 = d2;
            best_ent = ent;
            best_ecs = ecs;
        }
    }
    if (best_ent != 0) {
        ent_out = best_ent;
        ecs_out = best_ecs;
        return true;
    }
    return false;
}

void strip_trackers_on_vehicle(uintptr_t base, uint32_t ecs) {
    uint64_t comp = guarded_mod_comp(base, ecs);
    if (!comp) return;
    uint32_t seen = guarded_part_get(base, ecs, kTrackerSlotHash);
    if (seen != 0 && !is_tracker_item(seen)) {
        guarded_remove_part_on_comp(base, comp, seen);
    }
    for (uint32_t item : kTrackerItems) {
        guarded_remove_part_on_comp(base, comp, item);
    }
    guarded_remove_part_on_comp(base, comp, kTrackerSlotHash);
    Logger::write("vehicles: stripped trackers ecs=0x%X comp=0x%llX (was 0x%08X)",
                  ecs, static_cast<unsigned long long>(comp), seen);
}

// Install NITROUS_BOOST_BASIC (sound + flames + HUD bar) and ensure CVehicleECS_C12
// powertrain nitrous capacity (+0xA8) is enabled & bottle level (+0xA4) is 100% full.
bool enable_and_fill_nitrous(uintptr_t base, uint32_t ecs) {
    bool did_any = false;
    bool fitted_now = false;

    uint64_t comp = guarded_mod_comp(base, ecs);
    if (comp) {
        uint32_t cur_boost = guarded_part_get(base, ecs, kBoostSlotHash);
        if (cur_boost == 0) {
            if (guarded_fit_part_on_comp(base, comp, kNitrousBasicItem)) {
                fitted_now = true;
                did_any = true;
            }
        } else {
            did_any = true;
        }
    }

    if (fitted_now) Sleep(60);

    uint64_t pt = guarded_powertrain_comp(base, ecs);
    float final_cap = 0.0f;
    if (pt) {
        bool ok = seh::run_guarded([&] {
            auto* level = reinterpret_cast<float*>(pt + kNitrousLevelOff);
            auto* cap   = reinterpret_cast<float*>(pt + kNitrousCapOff);
            float c = *cap;
            if (!std::isfinite(c) || c <= 0.0f) {
                c = 100.0f;
                *cap = c;
            }
            *level = c;
            final_cap = c;
        });
        if (ok) did_any = true;
    }

    Logger::write("vehicles: nitrous ecs=0x%X fitted=%d pt=0x%llX cap=%.1f -> %s",
                  ecs, fitted_now ? 1 : 0, static_cast<unsigned long long>(pt),
                  final_cap, did_any ? "ok" : "none");
    return did_any;
}

// Pace FitPartOnComp calls in small batches of 2 so CVehicleModComponent's pending
// queue drains cleanly between frames with zero stutter or skeleton races.
int apply_pure_mechanical_upgrades(uintptr_t base, uint32_t ecs, const std::vector<uint32_t>& avail_slots) {
    std::unordered_set<uint32_t> targets(std::begin(kPureMechanicalSlots), std::end(kPureMechanicalSlots));
    std::vector<uint32_t> to_fit;
    to_fit.reserve(std::size(kPureMechanicalSlots));

    for (uint32_t slot : avail_slots) {
        if (targets.find(slot) == targets.end()) continue;
        std::vector<uint32_t> parts;
        if (!guarded_read_list(base, ecs, slot, ListKind::SlotParts, parts) || parts.empty()) continue;

        uint32_t best = 0;
        for (int i = static_cast<int>(parts.size()) - 1; i >= 0; --i) {
            if (parts[i] != 0 && !is_tracker_item(parts[i])) {
                best = parts[i];
                break;
            }
        }
        if (best == 0) continue;

        uint32_t cur = guarded_part_get(base, ecs, slot);
        if (cur == best) continue;
        to_fit.push_back(best);
    }

    int applied = 0;
    for (size_t i = 0; i < to_fit.size(); ++i) {
        uint64_t comp = guarded_mod_comp(base, ecs);
        if (!comp) break;
        if (guarded_fit_part_on_comp(base, comp, to_fit[i])) {
            ++applied;
        }
        if (((i + 1) % 2 == 0) && (i + 1 < to_fit.size())) {
            Sleep(35);
        }
    }
    return applied;
}

// Collect real game-existing full body kits for this specific vehicle:
//   1. Shop Pro Builds (0x46E7A30F: Racing/Off-Road/Classic/Muscle/Retro Builds)
//   2. Shop Styling / Aero full packages (0x11AF89BA / 0xF6A0EA1C) if present
//   3. Official vehicle kit presets (kPossiblePresetsRva, excluding bodyless police presets)
std::vector<KitChoice> gather_real_body_kits(uintptr_t base, uint32_t ecs, const std::vector<uint32_t>& avail_slots) {
    std::vector<KitChoice> out;
    std::unordered_set<uint32_t> seen;

    auto add_slot_kits = [&](uint32_t slot_hash, const char* kind_label) {
        if (std::find(avail_slots.begin(), avail_slots.end(), slot_hash) == avail_slots.end()) return;
        std::vector<uint32_t> parts;
        if (!guarded_read_list(base, ecs, slot_hash, ListKind::SlotParts, parts)) return;
        for (uint32_t p : parts) {
            if (p != 0 && !is_tracker_item(p) && seen.insert(p).second) {
                out.push_back({p, slot_hash, false, kind_label});
            }
        }
    };

    // Priority 1: Real Auto Shop Pro Builds (class-specialized full builds!)
    add_slot_kits(kProBuildsSlotHash, "Pro Build");

    // Priority 2: If no Pro Builds exist for this vehicle, check Styling / Aero packages
    if (out.empty()) {
        add_slot_kits(kStylingSlotHash, "Styling Kit");
        add_slot_kits(kAeroSlotHash, "Aero Kit");
    }

    // Priority 3: Official game presets (if fewer than 2 shop kits found)
    if (out.size() < 2) {
        std::vector<uint32_t> presets;
        if (guarded_read_list(base, ecs, 0, ListKind::PossiblePresets, presets)) {
            for (uint32_t pr : presets) {
                if (pr != 0 && !is_bodyless_preset(pr) && seen.insert(pr).second) {
                    out.push_back({pr, 0, true, "Shop Preset"});
                }
            }
        }
    }
    return out;
}

// Pick a random real game body kit on first click for a vehicle, then cycle to the next kit on repeat clicks.
bool apply_or_cycle_real_body_kit(uintptr_t base, uintptr_t ent, uint32_t ecs,
                                  const std::vector<uint32_t>& avail_slots,
                                  std::string& out_label, bool& used_preset) {
    used_preset = false;
    if (g_kit_cycle.ecs != ecs || g_kit_cycle.kits.empty()) {
        g_kit_cycle.ecs = ecs;
        g_kit_cycle.kits = gather_real_body_kits(base, ecs, avail_slots);
        g_kit_cycle.index = -1;
        Logger::write("vehicles: found %zu real game body kits/presets for ecs=0x%X",
                      g_kit_cycle.kits.size(), ecs);
    }

    if (g_kit_cycle.kits.empty()) {
        out_label = "no shop kits on this model";
        return false;
    }

    const int n = static_cast<int>(g_kit_cycle.kits.size());
    if (g_kit_cycle.index < 0) {
        // First click on this car: pick a random real kit (preferring one not currently fitted)
        uint64_t seed = GetTickCount64() ^ (static_cast<uint64_t>(ecs) * 2654435761ULL);
        int pick = static_cast<int>(fmix64(seed) % static_cast<uint64_t>(n));
        if (n > 1 && !g_kit_cycle.kits[pick].is_preset) {
            uint32_t cur = guarded_part_get(base, ecs, g_kit_cycle.kits[pick].slot);
            if (cur == g_kit_cycle.kits[pick].hash) {
                pick = (pick + 1) % n;
            }
        }
        g_kit_cycle.index = pick;
    } else {
        // Repeat click on same car: cycle to next available real kit
        g_kit_cycle.index = (g_kit_cycle.index + 1) % n;
    }

    const KitChoice& k = g_kit_cycle.kits[g_kit_cycle.index];
    bool ok = false;
    if (k.is_preset) {
        ok = guarded_apply_preset(base, ent, k.hash);
        used_preset = ok;
    } else {
        uint64_t comp = guarded_mod_comp(base, ecs);
        if (comp) ok = guarded_fit_part_on_comp(base, comp, k.hash);
    }

    out_label = std::string(k.kind) + " " + std::to_string(g_kit_cycle.index + 1) + "/" + std::to_string(n);
    Logger::write("vehicles: applied %s (hash=0x%08X, preset=%d) -> %s",
                  out_label.c_str(), k.hash, k.is_preset ? 1 : 0, ok ? "ok" : "fail");
    return ok;
}

// Find the player's currently occupied vehicle (zero pool scan via radio manager +0xF90)
// or closest vehicle within 15 m if on foot (region-cached read).
bool find_player_or_nearest_vehicle(uintptr_t base, uintptr_t& ent_out, uint32_t& ecs_out, bool& was_seated) {
    ent_out = 0;
    ecs_out = 0;
    was_seated = false;

    // 1. Fast path: player's currently occupied vehicle via Radio Manager +0xF90
    uintptr_t radio = 0;
    uintptr_t vt = 0;
    uintptr_t cur_veh = 0;
    if (wallet::peek_memory(base + kRadioMgrRva, &radio, 8) && pointer_like(radio) &&
        wallet::peek_memory(radio, &vt, 8) && vt == base + kRadioVtableRva &&
        wallet::peek_memory(radio + kRadioPlayerVehOff, &cur_veh, 8) && pointer_like(cur_veh)) {
        uint32_t ecs = 0;
        if (wallet::peek_memory(cur_veh + 0x9Cu, &ecs, 4) && ecs != 0 && guarded_mod_comp(base, ecs) != 0) {
            ent_out = cur_veh;
            ecs_out = ecs;
            was_seated = true;
            return true;
        }
    }

    // 2. On-foot fallback: scan RawVehiclePool for closest vehicle within 15 m
    Vec4 ppos{};
    float phead = 0.0f;
    if (!read_player_pose(base, ppos, phead)) return false;

    RawVehiclePool raw{};
    if (!read_raw_vehicle_pool(base, raw)) return false;

    std::vector<uint32_t> states(raw.capacity);
    if (!wallet::peek_memory(raw.slots, states.data(), states.size() * sizeof(uint32_t))) return false;

    RegionCheck storage_rc{};
    float best_dist_sq = 15.0f * 15.0f;
    for (size_t i = 0; i < states.size(); ++i) {
        // Verified at 0x140008C4C: occupied slots have (states[i] & raw.mask) == raw.mask.
        if ((states[i] & raw.mask) != raw.mask) continue;
        uintptr_t ent = raw.storage + i * raw.stride;
        uint8_t ent_type = 0;
        uint32_t ecs = 0;
        if (!storage_rc.read(ent + 0x30u, ent_type) || ent_type != 2u) continue;
        if (!storage_rc.read(ent + 0x9Cu, ecs) || ecs == 0) continue;

        Vec4 vpos{};
        if (!guarded_entity_coords(base, ent, vpos)) continue;
        float dx = vpos.x - ppos.x;
        float dy = vpos.y - ppos.y;
        float dz = vpos.z - ppos.z;
        float dist_sq = dx * dx + dy * dy + dz * dz;
        if (dist_sq < best_dist_sq && guarded_mod_comp(base, ecs) != 0) {
            best_dist_sq = dist_sq;
            ent_out = ent;
            ecs_out = ecs;
        }
    }
    return ent_out != 0;
}

} // namespace

void Catalog::load(const std::filesystem::path& optional_extra_txt) {
    entries_.clear();
    categories_.clear();
    categories_.push_back("All");

    std::set<std::string> cat_set;
    std::set<std::string> seen;

    auto add_entry = [&](const std::string& cat, const std::string& model, const std::string& display,
                         uint64_t key_ov, const std::vector<uint32_t>& presets,
                         const std::vector<uint32_t>& extras = {}) {
        if (model.empty()) return;
        std::string dedup = to_lower_ascii(cat) + "|" + to_lower_ascii(model) + "|" + to_lower_ascii(display);
        if (!seen.insert(dedup).second) return;

        VehicleEntry e{};
        e.category = cat.empty() ? "Other" : cat;
        e.model = model;
        e.display = display.empty() ? model : display;
        e.key = key_ov ? key_ov : model_key(model);
        if (e.key == 0) return;
        e.presets = presets;
        e.extra_parts = extras;
        static constexpr const char* kLargeModels[] = {
            "supervolito","volatus","maverick","seasparrow","shamal","nimbus","mallard","duster","mammatus",
            "phantom3","boxville","squalo","airgator","lurepredator","skivvy","rhode","marshall"
        };
        bool large_model = false;
        for (const char* lm : kLargeModels) { if (model == lm) { large_model = true; break; } }
        e.is_large = is_large_category(e.category) || large_model;
        e.search_blob = to_lower_ascii(e.display + " " + e.model + " " + e.category);
        entries_.push_back(std::move(e));
        cat_set.insert(cat.empty() ? "Other" : cat);
    };

    for (const auto& b : kBuiltinVehicles) {
        std::vector<uint32_t> ps, ex;
        for (uint32_t h : b.presets) if (h != 0) ps.push_back(h);
        for (uint32_t h : b.extra_parts) if (h != 0) ex.push_back(h);
        add_entry(b.category, b.model, b.display, b.key_override, ps, ex);
    }

    if (!optional_extra_txt.empty() && std::filesystem::exists(optional_extra_txt)) {
        std::ifstream in(optional_extra_txt);
        std::string line;
        while (std::getline(in, line)) {
            line = trim_ascii(line);
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> parts;
            size_t start = 0;
            while (true) {
                size_t bar = line.find('|', start);
                if (bar == std::string::npos) {
                    parts.push_back(trim_ascii(line.substr(start)));
                    break;
                }
                parts.push_back(trim_ascii(line.substr(start, bar - start)));
                start = bar + 1;
            }
            if (parts.size() < 2) continue;
            uint64_t ov = 0;
            if (parts.size() >= 3 && !parts[2].empty()) parse_hex_u64(parts[2], ov);
            std::string disp = parts[1];
            std::vector<uint32_t> ps;
            if (parts.size() >= 4) {
                size_t p = 0;
                while (p < parts[3].size()) {
                    size_t semi = parts[3].find(';', p);
                    std::string tok = trim_ascii(semi == std::string::npos ? parts[3].substr(p) : parts[3].substr(p, semi - p));
                    if (tok.rfind("name=", 0) == 0) disp = trim_ascii(tok.substr(5));
                    else if (tok.rfind("title=", 0) == 0 && disp == parts[1]) disp = trim_ascii(tok.substr(6));
                    else if (tok.rfind("preset=", 0) == 0) {
                        uint64_t pv = 0;
                        if (parse_hex_u64(tok.substr(7), pv)) ps.push_back(static_cast<uint32_t>(pv));
                    } else if (tok.rfind("presets=", 0) == 0) {
                        std::string plist = tok.substr(8);
                        size_t c = 0;
                        while (c < plist.size()) {
                            size_t comma = plist.find(',', c);
                            std::string item = trim_ascii(comma == std::string::npos ? plist.substr(c) : plist.substr(c, comma - c));
                            uint64_t pv = 0;
                            if (parse_hex_u64(item, pv)) ps.push_back(static_cast<uint32_t>(pv));
                            if (comma == std::string::npos) break;
                            c = comma + 1;
                        }
                    }
                    if (semi == std::string::npos) break;
                    p = semi + 1;
                }
            }
            add_entry(parts[0], parts[1], disp, ov, ps);
        }
    }

    static constexpr const char* kPreferredOrder[] = {
        "Rare & Special", "Super", "Sports", "Sports Classics", "Muscle", "Coupes & Sedans",
        "SUVs & Pickups", "Motorcycles & Bicycles", "Off-Road",
        "Helicopters", "Planes", "Boats", "Police & Service",
        "Emergency & Military", "Vans & Buses", "Industrial & Utility",
        "Trailers & Trains", "Special Versions"
    };
    for (const char* pref : kPreferredOrder) {
        if (cat_set.erase(pref) > 0) categories_.push_back(pref);
    }
    for (const auto& rem : cat_set) categories_.push_back(rem);
}

std::vector<VehicleEntry> Catalog::filter(int category_index, const std::string& query) const {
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

    uint64_t hex_query = 0;
    bool is_hex = parse_hex_u64(query, hex_query);

    std::vector<VehicleEntry> exact_prefix;
    std::vector<VehicleEntry> substring_hits;

    for (const auto& e : entries_) {
        if (!want_cat.empty() && e.category != want_cat) continue;
        if (tokens.empty()) { exact_prefix.push_back(e); continue; }
        if (is_hex && e.key == hex_query) { exact_prefix.push_back(e); continue; }
        bool match_all = true;
        for (const auto& t : tokens) {
            if (e.search_blob.find(t) == std::string::npos) { match_all = false; break; }
        }
        if (!match_all) continue;

        std::string dl = to_lower_ascii(e.display);
        std::string ml = to_lower_ascii(e.model);
        if (dl.rfind(tokens[0], 0) == 0 || ml.rfind(tokens[0], 0) == 0) exact_prefix.push_back(e);
        else substring_hits.push_back(e);
    }

    std::vector<VehicleEntry> out;
    out.reserve(exact_prefix.size() + substring_hits.size() + 1);
    out.insert(out.end(), exact_prefix.begin(), exact_prefix.end());
    out.insert(out.end(), substring_hits.begin(), substring_hits.end());

    std::string trimmed = trim_ascii(query);
    if (!trimmed.empty() && trimmed.find(' ') == std::string::npos) {
        bool already_exact = false;
        std::string low = to_lower_ascii(trimmed);
        for (const auto& e : out) {
            if (to_lower_ascii(e.model) == low || (is_hex && e.key == hex_query)) {
                already_exact = true;
                break;
            }
        }
        if (!already_exact) {
            VehicleEntry custom{};
            custom.category = "Custom";
            custom.model = trimmed;
            custom.display = "Spawn raw model: " + trimmed;
            custom.key = is_hex ? hex_query : model_key(trimmed);
            custom.is_custom = true;
            if (custom.key != 0) out.push_back(std::move(custom));
        }
    }
    return out;
}

bool bind(uintptr_t image_base, std::string* out_error) {
    if (!image_base) {
        if (out_error) *out_error = "Game image base is null";
        return false;
    }
    for (const Sig& s : kVehCoreSigs) {
        uint8_t got[12]{};
        if (!wallet::peek_memory(image_base + s.rva, got, 12) || std::memcmp(got, s.bytes, 12) != 0) {
            if (out_error) *out_error = std::string("Vehicle signature mismatch at ") + s.name;
            Logger::write("vehicles: core signature mismatch at %s (RVA 0x%08X)", s.name, s.rva);
            return false;
        }
    }
    bool mods_ok = true;
    for (const Sig& s : kVehModSigs) {
        uint8_t got[12]{};
        if (!wallet::peek_memory(image_base + s.rva, got, 12) || std::memcmp(got, s.bytes, 12) != 0) {
            Logger::write("vehicles: mod signature mismatch at %s (RVA 0x%08X)", s.name, s.rva);
            mods_ok = false;
            break;
        }
    }
    g_base.store(image_base, std::memory_order_release);
    g_mods_ok.store(mods_ok, std::memory_order_release);
    g_bound.store(true, std::memory_order_release);
    Logger::write("vehicles: bound to 0x%llX (core=3/3, mods/kits/repair/nitrous/stats=%s)",
                  static_cast<unsigned long long>(image_base), mods_ok ? "27/27 ok" : "off");
    return true;
}

bool is_bound() { return g_bound.load(std::memory_order_acquire); }
bool mods_supported() { return g_mods_ok.load(std::memory_order_acquire); }

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* out_report) {
    std::ifstream f(exe_path, std::ios::binary);
    if (!f) return false;
    auto read_at = [&](uint64_t off, void* dst, size_t n) -> bool {
        f.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        return static_cast<bool>(f.read(static_cast<char*>(dst), static_cast<std::streamsize>(n)));
    };
    uint32_t pe_off = 0;
    uint16_t num_sec = 0, opt_size = 0;
    if (!read_at(0x3C, &pe_off, 4)) return false;
    if (!read_at(pe_off + 6, &num_sec, 2)) return false;
    if (!read_at(pe_off + 20, &opt_size, 2)) return false;

    struct Sec { uint32_t va, vs, rp, rs; };
    std::vector<Sec> secs;
    uint64_t sec_off = pe_off + 24 + opt_size;
    for (uint16_t i = 0; i < num_sec; ++i) {
        uint32_t vals[4]{};
        if (!read_at(sec_off + i * 40 + 8, vals, 16)) return false;
        secs.push_back({vals[1], vals[0], vals[3], vals[2]});
    }
    auto rva_to_off = [&](uint32_t rva, uint64_t& off) -> bool {
        for (const auto& s : secs) {
            uint32_t span = std::max(s.vs, s.rs);
            if (rva >= s.va && rva < s.va + span) { off = s.rp + (rva - s.va); return true; }
        }
        return false;
    };

    int matched = 0, total = 0;
    auto check_list = [&](const Sig* arr, size_t n) -> bool {
        for (size_t i = 0; i < n; ++i) {
            ++total;
            uint64_t off = 0;
            uint8_t got[12]{};
            if (!rva_to_off(arr[i].rva, off) || !read_at(off, got, 12) || std::memcmp(got, arr[i].bytes, 12) != 0) {
                if (out_report) *out_report = std::string("Mismatch at ") + arr[i].name;
                return false;
            }
            ++matched;
        }
        return true;
    };

    bool ok = check_list(kVehCoreSigs, std::size(kVehCoreSigs)) && check_list(kVehModSigs, std::size(kVehModSigs));
    if (ok && out_report) {
        *out_report = "Vehicles & Mods: " + std::to_string(matched) + "/" + std::to_string(total) + " signatures";
    }
    return ok;
}

SpawnReport spawn_in_front_of_player(const VehicleEntry& entry, const Config& cfg) {
    SpawnReport rep{};
    if (!g_bound.load(std::memory_order_acquire)) {
        rep.message = "Vehicle spawner not bound to game";
        return rep;
    }
    if (entry.key == 0) {
        rep.message = "Invalid vehicle model key";
        return rep;
    }

    uintptr_t base = g_base.load(std::memory_order_acquire);
    wallet::ensure_title_tls(base);

    Vec4 pos{};
    float heading_rad = 0.0f;
    if (!read_player_pose(base, pos, heading_rad)) {
        rep.message = "No active player character right now";
        return rep;
    }

    float dist = entry.is_large ? cfg.spawn_distance_large : cfg.spawn_distance_car;
    float fx = -std::sin(heading_rad);
    float fy =  std::cos(heading_rad);
    float sx = pos.x + fx * dist;
    float sy = pos.y + fy * dist;
    float sz = pos.z + 0.65f;

    auto submit_request = [&](uint64_t model_val, uint8_t is_preset_flag, uint8_t is_var2_flag,
                              uint32_t& out_req_id, int& out_status, DWORD& out_code) -> bool {
        VehicleCreateRequest req{};
        req.model = model_val;
        req.region = -1;
        req.position = {sx, sy, sz, 0.0f};
        req.heading = heading_rad;
        req.flags[0x3Au - 0x38u] = 1u;
        req.flags[0x45u - 0x38u] = 1u;
        req.flags[0x46u - 0x38u] = is_preset_flag; // native Preset table 0x14A922F18 (verified at 0x1429FFA20 / 0x144AB91F6)
        req.flags[0x47u - 0x38u] = is_var2_flag;   // native Variation table 0x14A922F28 (verified at 0x1429FFA2A / 0x144AB926E)
        req.placement_radius = entry.is_large ? 5.0f : 3.0f;
        req.mod_capacity = 9u;
        req.mods = req.inline_mods;
        req.source_index = -1;

        out_req_id = 0xFFFFFFFFu;
        out_status = -1;
        out_code = 0;
        alignas(16) uintptr_t empty_callbacks[12]{};

        bool ok_call = false;
        dispatch::run_sync([&] {
            ok_call = seh::run_guarded([&] {
                out_req_id = reinterpret_cast<VehicleCreateSubmitFn>(base + kVehicleCreateSubmitRva)(
                    &req, empty_callbacks, &out_status);
            }, &out_code);
        }, 400);
        return ok_call;
    };

    const bool has_presets = !entry.presets.empty();
    const bool has_extras  = !entry.extra_parts.empty();
    const bool mods_ready  = g_mods_ok.load(std::memory_order_acquire);
    uint32_t preset_hash = 0;
    int preset_idx = 0;
    if (has_presets) {
        int& turn = g_spawn_preset_turn[entry.display];
        preset_idx = turn % static_cast<int>(entry.presets.size());
        ++turn;
        preset_hash = entry.presets[preset_idx];
    }

    auto variant_suffix = [&]() -> std::string {
        if (!has_presets || entry.presets.size() <= 1) return {};
        return " (Variant " + std::to_string(preset_idx + 1) + "/" + std::to_string(entry.presets.size()) + ")";
    };

    // Snapshot vehicle pool before spawning if we need to fit Rare/Special parts or Police bullbars
    RawVehiclePool before_raw{};
    std::vector<uint32_t> before_slots;
    bool have_snap = false;
    if ((has_presets || has_extras) && mods_ready && read_raw_vehicle_pool(base, before_raw)) {
        before_slots.resize(before_raw.capacity);
        have_snap = wallet::peek_memory(before_raw.slots, before_slots.data(), before_slots.size() * sizeof(uint32_t));
    }

    auto apply_post_spawn = [&](bool apply_preset_too) -> int {
        if (!have_snap || !mods_ready) return 0;
        uintptr_t spawned_ent = 0;
        uint32_t spawned_ecs = 0;
        for (int attempt = 0; attempt < 22; ++attempt) {
            Sleep(110);
            if (find_newly_spawned_near(base, before_raw, before_slots, sx, sy, sz, spawned_ent, spawned_ecs)) {
                break;
            }
        }
        if (!spawned_ent || !spawned_ecs) {
            Logger::write("vehicles: post-spawn could not locate '%s' within 2.4s", entry.display.c_str());
            return 0;
        }
        Sleep(80);
        int applied_count = 0;
        dispatch::run_sync([&] {
            if (apply_preset_too && preset_hash != 0) {
                if (guarded_apply_preset(base, spawned_ent, preset_hash)) ++applied_count;
            }
            if (has_extras) {
                uintptr_t comp = guarded_mod_comp(base, spawned_ecs);
                for (uint32_t ph : entry.extra_parts) {
                    if (!ph) continue;
                    bool ok_p = (comp != 0) && guarded_add_part_on_comp(base, comp, ph);
                    if (!ok_p) ok_p = guarded_apply_preset(base, spawned_ent, ph);
                    if (ok_p) ++applied_count;
                }
            }
        }, 500);
        Logger::write("vehicles: post-spawn '%s' ecs=0x%X applied=%d/%zu (preset=%d)",
                      entry.display.c_str(), spawned_ecs, applied_count, entry.extra_parts.size(),
                      apply_preset_too ? 1 : 0);
        return applied_count;
    };

    uint32_t req_id = 0xFFFFFFFFu;
    int status = -1;
    DWORD code = 0;

    // 1. Primary path for Police/Service/Special presets: Rockstar's native atomic preset spawn.
    if (has_presets) {
        const uint64_t preset_arg = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(preset_hash)));
        bool ok_p = submit_request(preset_arg, 1u, 0u, req_id, status, code);
        if (!ok_p) {
            Logger::write("vehicles: native preset submit faulted for '%s' (preset=0x%08X) code=0x%08lX",
                          entry.display.c_str(), preset_hash, code);
        } else if (status == 5 && req_id != 0xFFFFFFFFu) {
            rep.ok = true;
            rep.request_id = req_id;
            rep.status_code = status;
            if (has_extras) apply_post_spawn(false);
            rep.message = "Spawned " + entry.display + variant_suffix();
            Logger::write("vehicles: native preset spawn '%s' (preset=0x%08X %d/%zu, mode=preset) at (%.1f, %.1f, %.1f) -> status=%d req=%u",
                          entry.display.c_str(), preset_hash, preset_idx + 1, entry.presets.size(),
                          sx, sy, sz, status, req_id);
            return rep;
        } else {
            Logger::write("vehicles: native preset mode=preset rejected '%s' (preset=0x%08X) -> status=%d, trying variation mode",
                          entry.display.c_str(), preset_hash, status);
            bool ok_v = submit_request(preset_arg, 0u, 1u, req_id, status, code);
            if (ok_v && status == 5 && req_id != 0xFFFFFFFFu) {
                rep.ok = true;
                rep.request_id = req_id;
                rep.status_code = status;
                if (has_extras) apply_post_spawn(false);
                rep.message = "Spawned " + entry.display + variant_suffix();
                Logger::write("vehicles: native preset spawn '%s' (preset=0x%08X %d/%zu, mode=variation) at (%.1f, %.1f, %.1f) -> status=%d req=%u",
                              entry.display.c_str(), preset_hash, preset_idx + 1, entry.presets.size(),
                              sx, sy, sz, status, req_id);
                return rep;
            }
            Logger::write("vehicles: native preset mode=variation rejected '%s' (preset=0x%08X) -> status=%d, falling back to base+apply",
                          entry.display.c_str(), preset_hash, status);
        }
    }

    // 2. Normal vehicles, Rare & Special builds (base + unshoppable extra_parts), or preset fallback
    bool ok = submit_request(entry.key, 0u, 0u, req_id, status, code);
    if (!ok) {
        Logger::write("vehicles: submit faulted for '%s' (0x%016llX) code=0x%08lX",
                      entry.model.c_str(), static_cast<unsigned long long>(entry.key), code);
        rep.message = "Vehicle spawn faulted";
        return rep;
    }

    rep.request_id = req_id;
    rep.status_code = status;
    rep.ok = (status == 5 && req_id != 0xFFFFFFFFu);

    Logger::write("vehicles: spawn '%s' (key=0x%016llX) at (%.1f, %.1f, %.1f) -> status=%d req=%u",
                  entry.model.c_str(), static_cast<unsigned long long>(entry.key),
                  sx, sy, sz, status, req_id);

    if (rep.ok) {
        if ((has_presets || has_extras) && have_snap && mods_ready) {
            int n = apply_post_spawn(has_presets);
            if (n > 0) {
                rep.message = "Spawned " + entry.display + variant_suffix();
            } else {
                rep.message = "Spawned " + entry.display + " (base model; parts timed out)";
            }
        } else {
            rep.message = "Spawned " + entry.display;
        }
    } else {
        rep.message = "Spawn rejected for '" + entry.model + "' (status " + std::to_string(status) + ")";
    }
    return rep;
}

ModResult repair_active_vehicle() {
    ModResult out{};
    out.ok = false;

    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire)) {
        out.message = "Vehicle repair not bound to game";
        return out;
    }

    uintptr_t base = g_base.load(std::memory_order_acquire);
    wallet::ensure_title_tls(base);

    uintptr_t ent = 0;
    uint32_t ecs = 0;
    bool seated = false;
    if (!find_player_or_nearest_vehicle(base, ent, ecs, seated)) {
        out.message = "No vehicle found (sit in or stand near a car)";
        return out;
    }

    bool ok = false;
    dispatch::run_sync([&] { ok = guarded_fix_and_wash(base, ent, ecs); }, 400);
    out.ok = ok;
    out.message = std::string(seated ? "Current car: " : "Nearest car: ") +
                  (ok ? "Repaired & Washed" : "Repair failed");
    Logger::write("vehicles: repair_active_vehicle (seated=%d, ecs=0x%X) -> %s",
                  seated ? 1 : 0, ecs, ok ? "ok" : "fail");
    return out;
}

ModResult modify_active_vehicle(bool upgrade_engine, bool upgrade_body, bool strip_trackers, bool add_nitrous) {
    ModResult out{};
    out.ok = false;

    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire)) {
        out.message = "Vehicle mods not bound to game";
        return out;
    }

    uintptr_t base = g_base.load(std::memory_order_acquire);
    wallet::ensure_title_tls(base);

    uintptr_t ent = 0;
    uint32_t ecs = 0;
    bool seated = false;
    if (!find_player_or_nearest_vehicle(base, ent, ecs, seated)) {
        out.message = "No vehicle found (sit in or stand near a car)";
        Logger::write("vehicles: modify_active_vehicle found no vehicle");
        return out;
    }

    int eng = 0;
    bool kit_ok = false;
    bool kit_used_preset = false;
    std::string kit_label;
    bool nos_ok = false;

    if (strip_trackers) {
        dispatch::run_sync([&] { strip_trackers_on_vehicle(base, ecs); }, 400);
    }

    if (upgrade_body || upgrade_engine || add_nitrous) {
        dispatch::run_sync([&] { capture_stock_snapshot(base, ecs); }, 300);
    }

    std::vector<uint32_t> avail_slots;
    if (upgrade_body || upgrade_engine) {
        bool read_ok = false;
        dispatch::run_sync([&] { read_ok = guarded_read_list(base, ecs, 0, ListKind::Slots, avail_slots); }, 400);
        if (read_ok) {
            Logger::write("vehicles: active vehicle (seated=%d, ecs=0x%X) has %zu slots",
                          seated ? 1 : 0, ecs, avail_slots.size());
        }
    }

    // Apply real game Body Kit FIRST (if requested) so pure engine upgrades layer cleanly on top
    if (upgrade_body) {
        dispatch::run_sync([&] {
            kit_ok = apply_or_cycle_real_body_kit(base, ent, ecs, avail_slots, kit_label, kit_used_preset);
        }, 400);
        if (kit_ok && upgrade_engine) {
            Sleep(kit_used_preset ? 90 : 50);
        }
    }

    if (upgrade_engine && !avail_slots.empty()) {
        dispatch::run_sync([&] { eng = apply_pure_mechanical_upgrades(base, ecs, avail_slots); }, 400);
    }

    if (upgrade_engine || add_nitrous) {
        dispatch::run_sync([&] { nos_ok = enable_and_fill_nitrous(base, ecs); }, 400);
    }

    std::string prefix = seated ? "Current car:" : "Nearest car:";
    std::string msg = prefix;
    bool any = false;
    if (upgrade_body) {
        msg += " " + kit_label;
        any = true;
    }
    if (upgrade_engine) {
        msg += std::string(any ? "," : "") + " +" + std::to_string(eng) + " engine";
        any = true;
    }
    if (nos_ok && (upgrade_engine || add_nitrous)) {
        msg += std::string(any ? "," : "") + " NOS 100%";
        any = true;
    } else if (add_nitrous && !nos_ok) {
        msg += std::string(any ? "," : "") + " no nitrous powertrain";
        any = true;
    }
    if (strip_trackers) {
        msg += std::string(any ? "," : "") + " trackers stripped";
        any = true;
    }
    if (!any) msg = prefix + " no changes";

    out.ok = upgrade_body ? (kit_ok || upgrade_engine) : true;
    out.message = msg;
    Logger::write("vehicles: modify_active_vehicle -> %s", msg.c_str());
    return out;
}

const char* power_boost_label(int idx) {
    static constexpr const char* kLabels[kPowerBoostPresetCount] = { "1.0x", "1.5x", "2.0x", "3.0x", "5.0x" };
    return kLabels[std::clamp(idx, 0, kPowerBoostPresetCount - 1)];
}

float power_boost_value(int idx) {
    static constexpr float kVals[kPowerBoostPresetCount] = { 1.0f, 1.5f, 2.0f, 3.0f, 5.0f };
    return kVals[std::clamp(idx, 0, kPowerBoostPresetCount - 1)];
}

const char* top_speed_label(int idx) {
    static constexpr const char* kLabels[kTopSpeedPresetCount] = { "Stock", "+25%", "+50%", "+75%", "+100%" };
    return kLabels[std::clamp(idx, 0, kTopSpeedPresetCount - 1)];
}

float top_speed_value(int idx) {
    static constexpr float kVals[kTopSpeedPresetCount] = { 0.0f, 25.0f, 50.0f, 75.0f, 100.0f };
    return kVals[std::clamp(idx, 0, kTopSpeedPresetCount - 1)];
}

const char* dirt_level_label(int idx) {
    static constexpr const char* kLabels[kDirtPresetCount] = { "Clean", "Light", "Dusty", "Muddy", "Filthy" };
    return kLabels[std::clamp(idx, 0, kDirtPresetCount - 1)];
}

float dirt_level_value(int idx) {
    // GTA VI 1.0.2.1 SET_VEHICLE_DIRT_LEVEL (0x04A92AA0 -> 0x145E8B700) strictly validates 0.0f <= level <= 1.0f!
    static constexpr float kVals[kDirtPresetCount] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    return kVals[std::clamp(idx, 0, kDirtPresetCount - 1)];
}

CarModStatus get_car_mod_status() {
    CarModStatus st{};
    st.vehicle_god_mode  = g_veh_god_mode.load(std::memory_order_relaxed);
    st.bulletproof_tires = g_bulletproof_tires.load(std::memory_order_relaxed);
    st.infinite_nitrous  = g_inf_nitrous.load(std::memory_order_relaxed);
    st.auto_repair       = g_auto_repair.load(std::memory_order_relaxed);
    st.seatbelt          = g_seatbelt.load(std::memory_order_relaxed);
    st.zero_gravity      = g_zero_gravity.load(std::memory_order_relaxed);
    st.power_boost_idx   = g_power_boost_idx.load(std::memory_order_relaxed);
    st.top_speed_idx     = g_top_speed_idx.load(std::memory_order_relaxed);
    st.dirt_level_idx    = g_dirt_level_idx.load(std::memory_order_relaxed);
    return st;
}

bool needs_script_tick() {
    return g_veh_god_mode.load(std::memory_order_relaxed) ||
           g_bulletproof_tires.load(std::memory_order_relaxed) ||
           g_inf_nitrous.load(std::memory_order_relaxed) ||
           g_auto_repair.load(std::memory_order_relaxed) ||
           g_seatbelt.load(std::memory_order_relaxed) ||
           g_zero_gravity.load(std::memory_order_relaxed) ||
           (g_power_boost_idx.load(std::memory_order_relaxed) > 0) ||
           (g_top_speed_idx.load(std::memory_order_relaxed) > 0);
}

ModResult set_vehicle_god_mode(bool enabled) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    g_veh_god_mode.store(enabled, std::memory_order_relaxed);
    refresh_veh_tick_need();
    uintptr_t base = g_base.load(std::memory_order_acquire);
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) apply_god_to_veh(base, veh, enabled);
    }, 300);
    Logger::write("vehicles: god_mode = %s", enabled ? "ON" : "OFF");
    return {true, enabled ? "Vehicle God Mode ON (Invincible + Strong Axles)" : "Vehicle God Mode OFF"};
}

ModResult set_bulletproof_tires(bool enabled) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    g_bulletproof_tires.store(enabled, std::memory_order_relaxed);
    refresh_veh_tick_need();
    uintptr_t base = g_base.load(std::memory_order_acquire);
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) apply_bp_tires_to_veh(base, veh, enabled);
    }, 300);
    Logger::write("vehicles: bulletproof_tires = %s", enabled ? "ON" : "OFF");
    return {true, enabled ? "Bulletproof Tires ON" : "Bulletproof Tires OFF"};
}

ModResult set_infinite_nitrous(bool enabled) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    g_inf_nitrous.store(enabled, std::memory_order_relaxed);
    refresh_veh_tick_need();
    if (enabled) {
        uintptr_t base = g_base.load(std::memory_order_acquire);
        uintptr_t ent = 0; uint32_t ecs = 0; bool seated = false;
        if (find_player_or_nearest_vehicle(base, ent, ecs, seated)) {
            dispatch::run_sync([&] { enable_and_fill_nitrous(base, ecs); }, 400);
        }
    }
    Logger::write("vehicles: infinite_nitrous = %s", enabled ? "ON" : "OFF");
    return {true, enabled ? "Infinite Nitrous ON (Bottle locked at 100%)" : "Infinite Nitrous OFF"};
}

ModResult set_auto_repair(bool enabled) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    g_auto_repair.store(enabled, std::memory_order_relaxed);
    refresh_veh_tick_need();
    if (enabled) {
        uintptr_t base = g_base.load(std::memory_order_acquire);
        uintptr_t ent = 0; uint32_t ecs = 0;
        if (get_seated_veh_ptr_and_ecs(base, ent, ecs)) {
            dispatch::run_sync([&] { guarded_fix_and_wash(base, ent, ecs); }, 300);
        }
    }
    Logger::write("vehicles: auto_repair = %s", enabled ? "ON" : "OFF");
    return {true, enabled ? "Auto-Repair Vehicle ON" : "Auto-Repair Vehicle OFF"};
}

ModResult set_seatbelt(bool enabled) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    g_seatbelt.store(enabled, std::memory_order_relaxed);
    refresh_veh_tick_need();
    uintptr_t base = g_base.load(std::memory_order_acquire);
    dispatch::run_sync([&] {
        apply_seatbelt_to_ped(base, nat_player_ped(base), enabled);
    }, 300);
    Logger::write("vehicles: seatbelt = %s", enabled ? "ON" : "OFF");
    return {true, enabled ? "Seatbelt ON (No windshield eject / bike knock-off)" : "Seatbelt OFF"};
}

ModResult set_vehicle_gravity(bool zero_gravity) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    g_zero_gravity.store(zero_gravity, std::memory_order_relaxed);
    refresh_veh_tick_need();
    uintptr_t base = g_base.load(std::memory_order_acquire);
    bool had_veh = false;
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) {
            apply_gravity_to_veh(base, veh, zero_gravity);
            had_veh = true;
        }
    }, 300);
    Logger::write("vehicles: zero_gravity = %s (veh=%d)", zero_gravity ? "ON" : "OFF", had_veh ? 1 : 0);
    return {true, zero_gravity ? "Zero Gravity ON (Floaty vehicle)" : "Normal Vehicle Gravity restored"};
}

ModResult apply_power_boost(int preset_idx) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    preset_idx = std::clamp(preset_idx, 0, kPowerBoostPresetCount - 1);
    g_power_boost_idx.store(preset_idx, std::memory_order_relaxed);
    refresh_veh_tick_need();
    uintptr_t base = g_base.load(std::memory_order_acquire);
    float val = power_boost_value(preset_idx);
    bool applied = false;
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) {
            apply_power_to_veh(base, veh, val);
            g_last_tuned_veh = veh;
            applied = true;
        }
    }, 300);
    if (!applied) return {false, "Sit in or enter a vehicle first"};
    Logger::write("vehicles: power_boost -> %s (%.2f)", power_boost_label(preset_idx), double(val));
    return {true, std::string("Engine Power Boost -> ") + power_boost_label(preset_idx)};
}

ModResult apply_top_speed_boost(int preset_idx) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    preset_idx = std::clamp(preset_idx, 0, kTopSpeedPresetCount - 1);
    g_top_speed_idx.store(preset_idx, std::memory_order_relaxed);
    refresh_veh_tick_need();
    uintptr_t base = g_base.load(std::memory_order_acquire);
    float val = top_speed_value(preset_idx);
    bool applied = false;
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) {
            apply_top_speed_to_veh(base, veh, val);
            g_last_tuned_veh = veh;
            applied = true;
        }
    }, 300);
    if (!applied) return {false, "Sit in or enter a vehicle first"};
    Logger::write("vehicles: top_speed_boost -> %s (%.1f)", top_speed_label(preset_idx), double(val));
    return {true, std::string("Top Speed Boost -> ") + top_speed_label(preset_idx)};
}

ModResult apply_dirt_level(int preset_idx) {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    preset_idx = std::clamp(preset_idx, 0, kDirtPresetCount - 1);
    g_dirt_level_idx.store(preset_idx, std::memory_order_relaxed);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    wallet::ensure_title_tls(base);

    const float val = dirt_level_value(preset_idx);
    bool applied = false;
    float readback = -1.0f;

    // 1. Primary path: native SET_VEHICLE_DIRT_LEVEL (0.0f..1.0f) on current/last vehicle
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) {
            nat::NativeArgs a;
            a.push_entity(veh);
            a.push_f32(val);
            applied = nat::invoke_void(base, kNatSetVehDirtLevelRva, a);
        }
    }, 300);

    // 2. Also apply directly on DirtComponent (works on nearest vehicle within 15 m while on foot too)
    uintptr_t ent = 0; uint32_t ecs = 0; bool seated = false;
    if (find_player_or_nearest_vehicle(base, ent, ecs, seated) && ecs != 0) {
        dispatch::run_sync([&] {
            seh::run_guarded([&] {
                uint64_t dc = reinterpret_cast<ModCompFn>(base + kDirtCompRva)(ecs);
                if (pointer_like(dc)) {
                    reinterpret_cast<SetDirtFn>(base + kSetDirtRva)(dc, val, 0u, 0u, 1u, 0ULL);
                    readback = *reinterpret_cast<const float*>(dc + 0xA4);
                    applied = true;
                }
            });
        }, 300);
    }

    if (!applied) return {false, "No vehicle found (sit in or stand near a car)"};
    Logger::write("vehicles: dirt_level -> %s (%.2f, readback=%.2f)", dirt_level_label(preset_idx), double(val), double(readback));
    return {true, std::string("Vehicle Dirt Level -> ") + dirt_level_label(preset_idx)};
}

ModResult flip_active_vehicle() {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};
    uintptr_t base = g_base.load(std::memory_order_acquire);
    bool applied = false;
    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) {
            nat::NativeArgs a;
            a.push_entity(veh);
            a.push_bool(true);
            a.push_i32(0);
            a.push_bool(false);
            applied = nat::invoke_void(base, kNatSetVehOnGroundRva, a);
        }
    }, 300);
    if (!applied) return {false, "Sit in or enter a vehicle first"};
    Logger::write("vehicles: flip_active_vehicle -> ok");
    return {true, "Vehicle uprighted on wheels"};
}

ModResult reset_active_vehicle_to_stock() {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire))
        return {false, "Vehicle mods not bound"};

    uintptr_t base = g_base.load(std::memory_order_acquire);
    wallet::ensure_title_tls(base);

    uintptr_t ent = 0;
    uint32_t ecs = 0;
    bool seated = false;
    if (!find_player_or_nearest_vehicle(base, ent, ecs, seated)) {
        return {false, "No vehicle found (sit in or stand near a car)"};
    }

    // Reset runtime boost/gravity overrides to stock
    g_power_boost_idx.store(0, std::memory_order_relaxed);
    g_top_speed_idx.store(0, std::memory_order_relaxed);
    g_dirt_level_idx.store(0, std::memory_order_relaxed);
    g_zero_gravity.store(false, std::memory_order_relaxed);
    if (g_kit_cycle.ecs == ecs) g_kit_cycle = {};
    refresh_veh_tick_need();

    const StockSnapshot* snap = nullptr;
    for (const auto& s : g_stock_snaps) {
        if (s.ecs == ecs) { snap = &s; break; }
    }

    int removed = 0;
    int restored = 0;
    bool used_snap = (snap != nullptr);

    dispatch::run_sync([&] {
        auto veh = nat_active_vehicle(base, true);
        if (veh.valid()) {
            apply_power_to_veh(base, veh, 1.0f);
            apply_top_speed_to_veh(base, veh, 0.0f);
            apply_gravity_to_veh(base, veh, false);
        }

        uint64_t comp = guarded_mod_comp(base, ecs);
        if (comp) {
            if (snap) {
                std::vector<StockPart> now;
                if (read_fitted_parts(comp, now)) {
                    std::unordered_set<uint32_t> orig_set, now_set;
                    for (const auto& p : snap->parts) orig_set.insert(p.hash);
                    for (const auto& p : now) now_set.insert(p.hash);

                    for (const auto& p : now) {
                        if (p.hash != 0 && orig_set.find(p.hash) == orig_set.end()) {
                            if (guarded_remove_part_on_comp(base, comp, p.hash)) ++removed;
                        }
                    }
                    for (const auto& p : snap->parts) {
                        if (p.hash != 0 && now_set.find(p.hash) == now_set.end()) {
                            if (guarded_add_part_on_comp(base, comp, p.def)) ++restored;
                        }
                    }
                }
            } else {
                // External / pre-modded vehicle: remove aftermarket packages, nitrous, and mechanical upgrades
                const uint32_t kPkgSlots[] = {kProBuildsSlotHash, kStylingSlotHash, kAeroSlotHash, kBoostSlotHash};
                for (uint32_t sl : kPkgSlots) {
                    uint32_t fitted = guarded_part_get(base, ecs, sl);
                    if (fitted != 0 && guarded_remove_part_on_comp(base, comp, fitted)) ++removed;
                }
                for (uint32_t sl : kPureMechanicalSlots) {
                    uint32_t fitted = guarded_part_get(base, ecs, sl);
                    if (fitted != 0 && guarded_remove_part_on_comp(base, comp, fitted)) ++removed;
                }
            }
        }

        // Clear nitrous bottle capacity/level back to stock
        uint64_t pt = guarded_powertrain_comp(base, ecs);
        if (pt) {
            seh::run_guarded([&] {
                *reinterpret_cast<float*>(pt + kNitrousLevelOff) = 0.0f;
                *reinterpret_cast<float*>(pt + kNitrousCapOff) = 0.0f;
            });
        }
        guarded_fix_and_wash(base, ent, ecs);
    }, 500);

    char buf[128];
    if (used_snap) {
        std::snprintf(buf, sizeof(buf), "%s Reset to Stock (-%d mods, +%d factory parts)",
                      seated ? "Current car:" : "Nearest car:", removed, restored);
    } else {
        std::snprintf(buf, sizeof(buf), "%s Reset to Stock (-%d aftermarket mods, stock tune)",
                      seated ? "Current car:" : "Nearest car:", removed);
    }
    Logger::write("vehicles: reset_to_stock ecs=0x%X snap=%d -%d +%d", ecs, used_snap ? 1 : 0, removed, restored);
    return {true, buf};
}

// Executed on GTA VI's script thread ONLY when at least one car toggle/multiplier is active
void on_script_tick() {
    if (!g_bound.load(std::memory_order_acquire) || !g_mods_ok.load(std::memory_order_acquire)) return;
    if (!needs_script_tick()) return;

    uintptr_t base = g_base.load(std::memory_order_acquire);
    ULONGLONG now = GetTickCount64();

    // 1. Infinite Nitrous bottle lock (every 250 ms while seated — zero Sleep!)
    if (g_inf_nitrous.load(std::memory_order_relaxed) && (now - g_last_nos_tick_ms >= 250)) {
        g_last_nos_tick_ms = now;
        uintptr_t ent = 0; uint32_t ecs = 0;
        if (get_seated_veh_ptr_and_ecs(base, ent, ecs)) {
            uint64_t pt = guarded_powertrain_comp(base, ecs);
            if (pt) {
                seh::run_guarded([&] {
                    auto* level = reinterpret_cast<float*>(pt + kNitrousLevelOff);
                    auto* cap   = reinterpret_cast<float*>(pt + kNitrousCapOff);
                    float c = *cap;
                    if (!std::isfinite(c) || c <= 0.0f) { c = 100.0f; *cap = c; }
                    if (*level < c - 0.5f) *level = c;
                });
            }
        }
    }

    // 2. Auto-Repair while seated (every 1000 ms)
    if (g_auto_repair.load(std::memory_order_relaxed) && (now - g_last_rep_tick_ms >= 1000)) {
        g_last_rep_tick_ms = now;
        uintptr_t ent = 0; uint32_t ecs = 0;
        if (get_seated_veh_ptr_and_ecs(base, ent, ecs)) {
            seh::run_guarded([&] { reinterpret_cast<VehicleFixFn>(base + kVehicleFixRva)(ent); });
        }
    }

    // 3. Vehicle God Mode, Bulletproof Tires, Seatbelt, Zero-G, Power/Top-Speed boost (every 500 ms)
    if (now - g_last_veh_maint_ms >= 500) {
        g_last_veh_maint_ms = now;
        if (g_seatbelt.load(std::memory_order_relaxed)) {
            apply_seatbelt_to_ped(base, nat_player_ped(base), true);
        }
        auto veh = nat_active_vehicle(base, false);
        if (veh.valid()) {
            if (g_veh_god_mode.load(std::memory_order_relaxed))      apply_god_to_veh(base, veh, true);
            if (g_bulletproof_tires.load(std::memory_order_relaxed)) apply_bp_tires_to_veh(base, veh, true);
            if (g_zero_gravity.load(std::memory_order_relaxed))      apply_gravity_to_veh(base, veh, true);

            // Re-apply power & top-speed boosts when switching into a different vehicle
            if (veh != g_last_tuned_veh) {
                int pwr = g_power_boost_idx.load(std::memory_order_relaxed);
                int spd = g_top_speed_idx.load(std::memory_order_relaxed);
                if (pwr > 0) apply_power_to_veh(base, veh, power_boost_value(pwr));
                if (spd > 0) apply_top_speed_to_veh(base, veh, top_speed_value(spd));
                g_last_tuned_veh = veh;
            }
        }
    }
}

} // namespace mm::vehicles
