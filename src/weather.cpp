#include "weather.hpp"
#include "native_call.hpp"
#include "script_dispatch.hpp"
#include "seh_guard.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace mm::weather {
namespace {

// Verified GTA VI Xbox 1.0.2.1 RVAs (PE timestamp 0x6AF783D4)
constexpr uintptr_t kNatSetWeatherTypeRva       = 0x03E920D0u; // SET_WEATHER_TYPE(hash, now, persist, overTime, sec, flags, p6)
constexpr uintptr_t kNatSetWeatherFrozenRva     = 0x03E91FC0u; // _SET_WEATHER_TYPE_FROZEN(bool)
constexpr uintptr_t kNatClearOverrideWeatherRva = 0x03E830B0u; // CLEAR_OVERRIDE_WEATHER()
constexpr uintptr_t kNatClearWeatherPersistRva  = 0x03E83470u; // CLEAR_WEATHER_TYPE_PERSIST()
constexpr uintptr_t kNatSetRandomWeatherRva     = 0x03E91440u; // SET_RANDOM_WEATHER_TYPE(bool, bool)
constexpr uintptr_t kNatGetNextWeatherRva       = 0x03E86810u; // GET_NEXT_WEATHER_TYPE_HASH_NAME() -> uint32
constexpr uintptr_t kNatGetPrevWeatherRva       = 0x03E86EC0u; // GET_PREV_WEATHER_TYPE_HASH_NAME() -> uint32
constexpr uintptr_t kNatGetForcedWeatherRva     = 0x03E88890u; // _GET_FORCED_WEATHER(uint32*, uint32*)
constexpr uintptr_t kNatSetRainRva              = 0x03E913F0u; // SET_RAIN(float)
constexpr uintptr_t kNatSetWindSpeedRva         = 0x03E921A0u; // SET_WIND_SPEED(float)
constexpr uintptr_t kNatSetWetnessOverrideRva   = 0x03E92150u; // VI_SET_WETNESS_OVERRIDE(float)
constexpr uintptr_t kNatClearWetnessOverrideRva = 0x03E834B0u; // VI_CLEAR_WETNESS_OVERRIDE()
constexpr uintptr_t kNatForceLightningRva       = 0x03E84720u; // FORCE_LIGHTNING_FLASH()
constexpr uintptr_t kNatSetTransTimecycleRva    = 0x03C16820u; // SET_TRANSITION_TIMECYCLE_MODIFIER(uint32 hash, float sec)
constexpr uintptr_t kNatSetTimecycleStrengthRva = 0x03C16580u; // SET_TIMECYCLE_MODIFIER_STRENGTH(float)
constexpr uintptr_t kNatClearTimecycleRva       = 0x03C066F0u; // CLEAR_TIMECYCLE_MODIFIER()
constexpr uintptr_t kNatGetTimecycleIdxRva      = 0x03C0C9D0u; // GET_TIMECYCLE_MODIFIER_INDEX() -> int
constexpr uintptr_t kSnowReaderRva              = 0x01F6D020u; // vmovss xmm0, [rip+0x08BD93DC] -> 0xAB46408
constexpr uintptr_t kSnowOverrideRva            = 0x0AB46408u; // float snow override (-0.01f = off, 0..1 = active)
constexpr uintptr_t kNatSetClockTimeRva         = 0x03CD69A0u; // SET_CLOCK_TIME(h, m, s, bool)
constexpr uintptr_t kNatPauseClockRva           = 0x03CD53C0u; // PAUSE_CLOCK(bool, bool)
constexpr uintptr_t kNatGetClockHoursRva        = 0x03CD0E10u; // GET_CLOCK_HOURS() -> int
constexpr uintptr_t kNatGetClockMinutesRva      = 0x03CD0E60u; // GET_CLOCK_MINUTES() -> int

struct Sig {
    const char* name;
    uint32_t rva;
    uint8_t bytes[12];
};

constexpr Sig kWeatherSigs[] = {
    {"kNatSetWeatherTypeRva",       uint32_t(kNatSetWeatherTypeRva),       {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetWeatherFrozenRva",     uint32_t(kNatSetWeatherFrozenRva),     {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatClearOverrideWeatherRva", uint32_t(kNatClearOverrideWeatherRva), {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x78, 0x21, 0x48}},
    {"kNatClearWeatherPersistRva",  uint32_t(kNatClearWeatherPersistRva),  {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x78, 0x21, 0x48}},
    {"kNatSetRandomWeatherRva",     uint32_t(kNatSetRandomWeatherRva),     {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetNextWeatherRva",       uint32_t(kNatGetNextWeatherRva),       {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetPrevWeatherRva",       uint32_t(kNatGetPrevWeatherRva),       {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetForcedWeatherRva",     uint32_t(kNatGetForcedWeatherRva),     {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetRainRva",              uint32_t(kNatSetRainRva),              {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetWindSpeedRva",         uint32_t(kNatSetWindSpeedRva),         {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetWetnessOverrideRva",   uint32_t(kNatSetWetnessOverrideRva),   {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatClearWetnessOverrideRva", uint32_t(kNatClearWetnessOverrideRva), {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x78, 0x21, 0x48}},
    {"kNatForceLightningRva",       uint32_t(kNatForceLightningRva),       {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x78, 0x21, 0x48}},
    {"kNatSetTransTimecycleRva",    uint32_t(kNatSetTransTimecycleRva),    {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetTimecycleStrengthRva", uint32_t(kNatSetTimecycleStrengthRva), {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatClearTimecycleRva",       uint32_t(kNatClearTimecycleRva),       {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x78, 0x21, 0x48}},
    {"kNatGetTimecycleIdxRva",      uint32_t(kNatGetTimecycleIdxRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kSnowReaderRva",              uint32_t(kSnowReaderRva),              {0x48, 0x83, 0xEC, 0x28, 0xC5, 0xFA, 0x10, 0x05, 0xDC, 0x93, 0xBD, 0x08}},
    {"kNatSetClockTimeRva",         uint32_t(kNatSetClockTimeRva),         {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatPauseClockRva",           uint32_t(kNatPauseClockRva),           {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetClockHoursRva",        uint32_t(kNatGetClockHoursRva),        {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatGetClockMinutesRva",      uint32_t(kNatGetClockMinutesRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
};

struct WeatherDef {
    const char* id;
    const char* label;
};

constexpr WeatherDef kWeatherTypes[kWeatherTypeCount] = {
    {"am_sunny",             "Sunny"},
    {"am_clear",             "Clear"},
    {"am_clear_cool",        "Clear, Cool"},
    {"am_highpressure",      "High Pressure"},
    {"am_highpressure_cool", "High Pressure, Cool"},
    {"am_scattered_clouds",  "Scattered Clouds"},
    {"am_clouds",            "Cloudy"},
    {"am_mixed",             "Mixed Clouds"},
    {"am_mixed_heavy",       "Heavy Clouds"},
    {"am_overcast_light",    "Light Overcast"},
    {"am_overcast_bright",   "Bright Overcast"},
    {"am_overcast",          "Overcast"},
    {"am_haze",              "Haze"},
    {"am_haze_cool",         "Haze, Cool"},
    {"am_veryhaze",          "Heavy Haze"},
    {"am_misty",             "Misty"},
    {"am_patchymist",        "Patchy Mist"},
    {"am_fog",               "Fog"},
    {"am_veryfoggy",         "Thick Fog"},
    {"am_seafog",            "Sea Fog"},
    {"am_drizzle",           "Drizzle"},
    {"am_shower",            "Showers"},
    {"am_heavyshowera",      "Heavy Showers"},
    {"am_heavyshowerb",      "Heavy Showers 2"},
    {"am_rain",              "Rain"},
    {"am_heavyrain",         "Heavy Rain"},
    {"am_convection",        "Storm Clouds"},
    {"am_thunder",           "Thunder"},
    {"am_thunder_lightning", "Thunder & Lightning"},
    {"am_thunder_storm",     "Thunderstorm"},
    {"am_tropical_storm",    "Tropical Storm"},
    {"am_hurricane",         "Hurricane"},
    {"sandstorm",            "Sandstorm"},
};

constexpr const char* kRainLabels[kRainPresetCount] = {
    "Weather Decides", "None", "Drizzle", "Light Rain", "Rain", "Heavy Rain"
};
constexpr const char* kRainMods[kRainPresetCount] = {
    nullptr, "w_mod_precip_0", "w_mod_precip_100_drizzle", "w_mod_precip_40_rain",
    "w_mod_precip_100_rain", "w_mod_precip_100_heavyrain"
};

constexpr const char* kWindLabels[kWindPresetCount] = {
    "Weather Decides", "Calm", "Breeze", "Windy", "Strong", "Gale"
};
constexpr float kWindSpeeds[kWindPresetCount] = { -1.0f, 0.0f, 3.0f, 6.0f, 9.0f, 12.0f };

constexpr const char* kWetnessLabels[kWetnessPresetCount] = {
    "Weather Decides", "Dry (0%)", "Damp (35%)", "Wet (70%)", "Soaked (100%)"
};
constexpr float kWetnessVals[kWetnessPresetCount] = { -1.0f, 0.0f, 0.35f, 0.70f, 1.0f };

struct SnowPreset {
    const char* label;
    const char* weather_id;
    float hail_strength;
    float wind;
    float snow_level;
};
constexpr SnowPreset kSnowPresets[kSnowPresetCount] = {
    {"Off",      nullptr,       0.0f, -1.0f, -0.01f},
    {"Flurries", "am_drizzle",  0.6f, -1.0f,  0.40f},
    {"Light",    "am_drizzle",  1.0f, -1.0f,  0.60f},
    {"Medium",   "am_rain",     1.0f, -1.0f,  0.80f},
    {"Heavy",    "am_heavyrain",1.0f, -1.0f,  1.00f},
    {"Blizzard", "am_heavyrain",1.0f, 12.0f,  1.00f},
};

struct TimePreset {
    const char* label;
    int hour;
    int minute;
};
constexpr TimePreset kTimePresets[kTimePresetCount] = {
    {"Dawn (05:30)",        5, 30},
    {"Morning (08:30)",     8, 30},
    {"Noon (12:00)",       12,  0},
    {"Afternoon (15:30)",  15, 30},
    {"Golden Hour (17:45)",17, 45},
    {"Night (21:30)",      21, 30},
    {"Midnight (00:00)",    0,  0},
};

std::atomic<uintptr_t> g_base{0};
std::atomic<bool> g_bound{false};
std::atomic<int>  g_weather_idx{0};
std::atomic<bool> g_weather_forced{false};
std::atomic<bool> g_weather_frozen{false};
std::atomic<int>  g_rain_idx{0};
std::atomic<int>  g_wind_idx{0};
std::atomic<int>  g_wetness_idx{0};
std::atomic<int>  g_snow_idx{0};
std::atomic<int>  g_time_idx{2};
std::atomic<bool> g_time_frozen{false};
uint32_t g_saved_game_weather = 0;

bool rpm_copy(uintptr_t addr, void* dst, size_t n) {
    if (addr < 0x10000u || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), dst, n, &got) && got == n;
}

void write_snow_level(uintptr_t base, float level) {
    MEMORY_BASIC_INFORMATION mi{};
    uintptr_t addr = base + kSnowOverrideRva;
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mi, sizeof(mi)) ||
        mi.State != MEM_COMMIT || !(mi.Protect & 0xCC)) return;
    seh::run_guarded([&] { *reinterpret_cast<float*>(addr) = level; });
}

void force_weather_hash(uintptr_t base, uint32_t hash, bool swap_clouds) {
    nat::NativeArgs a;
    a.push_u32(hash);
    a.push_bool(true);  // now
    a.push_bool(true);  // persist
    a.push_bool(false); // overTime
    a.push_f32(0.0f);   // seconds
    a.push_i32(swap_clouds ? 2 : 0); // bit 1 = switch clouds immediately
    a.push_i32(0);
    nat::invoke_void(base, kNatSetWeatherTypeRva, a);
}

void apply_tc_mod(uintptr_t base, const char* name, float strength) {
    if (!name) {
        nat::invoke_void(base, kNatClearTimecycleRva);
        return;
    }
    uint32_t h = nat::joaat_lower(name);
    {
        nat::NativeArgs a;
        a.push_u32(h);
        a.push_f32(1.0f);
        nat::invoke_void(base, kNatSetTransTimecycleRva, a);
    }
    {
        nat::NativeArgs a;
        a.push_f32(strength);
        nat::invoke_void(base, kNatSetTimecycleStrengthRva, a);
    }
}

uint32_t read_forced_persist(uintptr_t base) {
    alignas(16) uint32_t persist = 0, other = 0;
    nat::NativeArgs a;
    a.buf[a.n++] = reinterpret_cast<uint64_t>(&persist);
    a.buf[a.n++] = reinterpret_cast<uint64_t>(&other);
    nat::invoke_void(base, kNatGetForcedWeatherRva, a);
    return persist;
}

} // namespace

const char* weather_type_label(int idx) { return kWeatherTypes[std::clamp(idx, 0, kWeatherTypeCount - 1)].label; }
const char* weather_type_id(int idx)    { return kWeatherTypes[std::clamp(idx, 0, kWeatherTypeCount - 1)].id; }
const char* rain_preset_label(int idx)  { return kRainLabels[std::clamp(idx, 0, kRainPresetCount - 1)]; }
const char* wind_preset_label(int idx)  { return kWindLabels[std::clamp(idx, 0, kWindPresetCount - 1)]; }
const char* wetness_preset_label(int idx){ return kWetnessLabels[std::clamp(idx, 0, kWetnessPresetCount - 1)]; }
const char* snow_preset_label(int idx)  { return kSnowPresets[std::clamp(idx, 0, kSnowPresetCount - 1)].label; }
const char* time_preset_label(int idx)  { return kTimePresets[std::clamp(idx, 0, kTimePresetCount - 1)].label; }

bool bind(uintptr_t image_base, std::string* err) {
    g_bound.store(false, std::memory_order_release);
    if (!image_base) { if (err) *err = "null image base"; return false; }
    for (const auto& s : kWeatherSigs) {
        uint8_t got[12]{};
        if (!rpm_copy(image_base + s.rva, got, 12) || std::memcmp(got, s.bytes, 12) != 0) {
            if (err) *err = std::string("weather signature mismatch at ") + s.name;
            Logger::write("weather: signature mismatch at %s (0x%08X)", s.name, s.rva);
            return false;
        }
    }
    g_base.store(image_base, std::memory_order_release);
    g_bound.store(true, std::memory_order_release);
    Logger::write("weather: bound cleanly (%zu/%zu signatures verified)", std::size(kWeatherSigs), std::size(kWeatherSigs));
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
    for (const auto& s : kWeatherSigs) {
        uint32_t foff = 0;
        if (!rva_to_file(s.rva, foff)) { if (report) *report = std::string("unmapped RVA ") + s.name; return false; }
        uint8_t buf[12]{};
        f.seekg(foff);
        f.read(reinterpret_cast<char*>(buf), 12);
        if (std::memcmp(buf, s.bytes, 12) != 0) { if (report) *report = std::string("mismatch at ") + s.name; return false; }
        ++matched;
    }
    if (report) *report = "weather: " + std::to_string(matched) + "/" + std::to_string(std::size(kWeatherSigs)) + " signatures match 1.0.2.1";
    return true;
}

WorldStatus get_cached_status() {
    WorldStatus ws{};
    ws.valid           = g_bound.load(std::memory_order_relaxed);
    ws.weather_idx     = g_weather_idx.load(std::memory_order_relaxed);
    ws.weather_forced  = g_weather_forced.load(std::memory_order_relaxed);
    ws.weather_frozen  = g_weather_frozen.load(std::memory_order_relaxed);
    ws.rain_idx        = g_rain_idx.load(std::memory_order_relaxed);
    ws.wind_idx        = g_wind_idx.load(std::memory_order_relaxed);
    ws.wetness_idx     = g_wetness_idx.load(std::memory_order_relaxed);
    ws.snow_idx        = g_snow_idx.load(std::memory_order_relaxed);
    ws.time_preset_idx = g_time_idx.load(std::memory_order_relaxed);
    ws.time_frozen     = g_time_frozen.load(std::memory_order_relaxed);
    return ws;
}

WorldStatus read_status() {
    WorldStatus st{};
    st.weather_idx    = g_weather_idx.load(std::memory_order_relaxed);
    st.weather_forced = g_weather_forced.load(std::memory_order_relaxed);
    st.weather_frozen = g_weather_frozen.load(std::memory_order_relaxed);
    st.rain_idx       = g_rain_idx.load(std::memory_order_relaxed);
    st.wind_idx       = g_wind_idx.load(std::memory_order_relaxed);
    st.wetness_idx    = g_wetness_idx.load(std::memory_order_relaxed);
    st.snow_idx       = g_snow_idx.load(std::memory_order_relaxed);
    st.time_preset_idx= g_time_idx.load(std::memory_order_relaxed);
    st.time_frozen    = g_time_frozen.load(std::memory_order_relaxed);
    if (!g_bound.load(std::memory_order_acquire)) return st;

    uintptr_t base = g_base.load(std::memory_order_acquire);
    dispatch::run_sync([&] {
        st.hour   = std::clamp(nat::invoke_i32(base, kNatGetClockHoursRva, {}, 12), 0, 23);
        st.minute = std::clamp(nat::invoke_i32(base, kNatGetClockMinutesRva, {}, 0), 0, 59);
        st.valid  = true;
    }, 200);
    return st;
}

WeatherResult apply_weather(int type_idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    type_idx = std::clamp(type_idx, 0, kWeatherTypeCount - 1);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    const auto& wt = kWeatherTypes[type_idx];
    const uint32_t hash = nat::joaat_lower(wt.id);

    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uint32_t before = static_cast<uint32_t>(nat::invoke_i32(base, kNatGetNextWeatherRva));
        if (!g_weather_forced.load(std::memory_order_relaxed) && before != 0) {
            g_saved_game_weather = before;
        }
        // Clear snow if user picks a regular weather
        if (g_snow_idx.load(std::memory_order_relaxed) > 0) {
            write_snow_level(base, -0.01f);
            apply_tc_mod(base, nullptr, 0.0f);
            g_snow_idx.store(0, std::memory_order_relaxed);
        }
        force_weather_hash(base, hash, true);
        if (g_weather_frozen.load(std::memory_order_relaxed)) {
            nat::NativeArgs f; f.push_bool(true);
            nat::invoke_void(base, kNatSetWeatherFrozenRva, f);
        }
        uint32_t next = static_cast<uint32_t>(nat::invoke_i32(base, kNatGetNextWeatherRva));
        g_weather_idx.store(type_idx, std::memory_order_relaxed);
        g_weather_forced.store(true, std::memory_order_relaxed);
        Logger::write("weather: applied %s (%s 0x%08X) -> next=0x%08X", wt.label, wt.id, hash, next);
        res = {true, std::string("Weather -> ") + wt.label};
    }, 300);
    return res;
}

WeatherResult set_weather_frozen(bool frozen) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    uintptr_t base = g_base.load(std::memory_order_acquire);
    g_weather_frozen.store(frozen, std::memory_order_relaxed);
    dispatch::run_sync([&] {
        nat::NativeArgs a; a.push_bool(frozen);
        nat::invoke_void(base, kNatSetWeatherFrozenRva, a);
    }, 250);
    Logger::write("weather: frozen = %s", frozen ? "ON" : "OFF");
    return {true, frozen ? "Weather Frozen (locked to current sky)" : "Weather Unfrozen"};
}

WeatherResult release_weather() {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        g_weather_forced.store(false, std::memory_order_relaxed);
        g_weather_frozen.store(false, std::memory_order_relaxed);
        g_rain_idx.store(0, std::memory_order_relaxed);
        g_wind_idx.store(0, std::memory_order_relaxed);
        g_wetness_idx.store(0, std::memory_order_relaxed);
        g_snow_idx.store(0, std::memory_order_relaxed);

        write_snow_level(base, -0.01f);
        apply_tc_mod(base, nullptr, 0.0f);
        { nat::NativeArgs a; a.push_bool(false); nat::invoke_void(base, kNatSetWeatherFrozenRva, a); }
        nat::invoke_void(base, kNatClearOverrideWeatherRva);
        nat::invoke_void(base, kNatClearWeatherPersistRva);
        nat::invoke_void(base, kNatClearWetnessOverrideRva);
        { nat::NativeArgs a; a.push_f32(-1.0f); nat::invoke_void(base, kNatSetRainRva, a); }
        { nat::NativeArgs a; a.push_f32(-1.0f); nat::invoke_void(base, kNatSetWindSpeedRva, a); }

        // Hand control back cleanly to GTA VI's weather cycle if a non-cycle AM_* type remained persistent
        uint32_t next_h = static_cast<uint32_t>(nat::invoke_i32(base, kNatGetNextWeatherRva));
        for (uint32_t h : {g_saved_game_weather, next_h}) {
            if (!read_forced_persist(base)) break;
            if (!h) continue;
            nat::NativeArgs a;
            a.push_u32(h); a.push_bool(true); a.push_bool(false); a.push_bool(false);
            a.push_f32(0.0f); a.push_i32(0); a.push_i32(0);
            nat::invoke_void(base, kNatSetWeatherTypeRva, a);
        }
        if (read_forced_persist(base)) {
            nat::NativeArgs rnd; rnd.push_bool(true); rnd.push_bool(false);
            nat::invoke_void(base, kNatSetRandomWeatherRva, rnd);
        }
        Logger::write("weather: released back to dynamic game cycle");
        res = {true, "Weather released to normal game cycle"};
    }, 300);
    return res;
}

WeatherResult apply_rain_preset(int idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    idx = std::clamp(idx, 0, kRainPresetCount - 1);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        if (g_snow_idx.load(std::memory_order_relaxed) > 0) {
            write_snow_level(base, -0.01f);
            g_snow_idx.store(0, std::memory_order_relaxed);
        }
        g_rain_idx.store(idx, std::memory_order_relaxed);
        apply_tc_mod(base, kRainMods[idx], 1.0f);
        Logger::write("weather: rain preset -> %s", kRainLabels[idx]);
        res = {true, std::string("Rain Intensity -> ") + kRainLabels[idx]};
    }, 250);
    return res;
}

WeatherResult apply_wind_preset(int idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    idx = std::clamp(idx, 0, kWindPresetCount - 1);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        g_wind_idx.store(idx, std::memory_order_relaxed);
        nat::NativeArgs a; a.push_f32(kWindSpeeds[idx]);
        nat::invoke_void(base, kNatSetWindSpeedRva, a);
        Logger::write("weather: wind -> %s (%.1f)", kWindLabels[idx], double(kWindSpeeds[idx]));
        res = {true, std::string("Wind Speed -> ") + kWindLabels[idx]};
    }, 250);
    return res;
}

WeatherResult apply_wetness_preset(int idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    idx = std::clamp(idx, 0, kWetnessPresetCount - 1);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        g_wetness_idx.store(idx, std::memory_order_relaxed);
        if (idx == 0) {
            nat::invoke_void(base, kNatClearWetnessOverrideRva);
        } else {
            nat::NativeArgs a; a.push_f32(kWetnessVals[idx]);
            nat::invoke_void(base, kNatSetWetnessOverrideRva, a);
        }
        Logger::write("weather: wetness -> %s", kWetnessLabels[idx]);
        res = {true, std::string("Ground Wetness -> ") + kWetnessLabels[idx]};
    }, 250);
    return res;
}

WeatherResult apply_snow_preset(int idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    idx = std::clamp(idx, 0, kSnowPresetCount - 1);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    const auto& sp = kSnowPresets[idx];
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        g_snow_idx.store(idx, std::memory_order_relaxed);
        g_rain_idx.store(0, std::memory_order_relaxed);
        if (idx == 0) {
            write_snow_level(base, -0.01f);
            apply_tc_mod(base, nullptr, 0.0f);
            { nat::NativeArgs a; a.push_f32(-1.0f); nat::invoke_void(base, kNatSetWindSpeedRva, a); }
            g_wind_idx.store(0, std::memory_order_relaxed);
            res = {true, "Snow OFF"};
        } else {
            force_weather_hash(base, nat::joaat_lower(sp.weather_id), true);
            g_weather_forced.store(true, std::memory_order_relaxed);
            apply_tc_mod(base, "w_mod_misc_hail", sp.hail_strength);
            write_snow_level(base, sp.snow_level);
            if (sp.wind >= 0.0f) {
                nat::NativeArgs a; a.push_f32(sp.wind);
                nat::invoke_void(base, kNatSetWindSpeedRva, a);
            }
            res = {true, std::string("Snow -> ") + sp.label};
        }
        Logger::write("weather: snow -> %s", sp.label);
    }, 300);
    return res;
}

WeatherResult trigger_lightning() {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        nat::invoke_void(base, kNatForceLightningRva);
        res = {true, "Lightning flash triggered"};
    }, 250);
    return res;
}

WeatherResult apply_time_preset(int idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    idx = std::clamp(idx, 0, kTimePresetCount - 1);
    uintptr_t base = g_base.load(std::memory_order_acquire);
    const auto& tp = kTimePresets[idx];
    WeatherResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        g_time_idx.store(idx, std::memory_order_relaxed);
        nat::NativeArgs a;
        a.push_i32(tp.hour);
        a.push_i32(tp.minute);
        a.push_i32(0);
        a.push_bool(true);
        nat::invoke_void(base, kNatSetClockTimeRva, a);
        Logger::write("weather: clock -> %02d:%02d (%s)", tp.hour, tp.minute, tp.label);
        res = {true, std::string("Time -> ") + tp.label};
    }, 250);
    return res;
}

WeatherResult set_time_frozen(bool frozen) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weather module not bound"};
    uintptr_t base = g_base.load(std::memory_order_acquire);
    g_time_frozen.store(frozen, std::memory_order_relaxed);
    dispatch::run_sync([&] {
        nat::NativeArgs a;
        a.push_bool(frozen);
        a.push_bool(false);
        nat::invoke_void(base, kNatPauseClockRva, a);
    }, 250);
    Logger::write("weather: time_frozen = %s", frozen ? "ON" : "OFF");
    return {true, frozen ? "Time Frozen" : "Time Resumed"};
}

} // namespace mm::weather
