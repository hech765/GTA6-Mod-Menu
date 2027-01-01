#pragma once

#include "common.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace mm::weather {

struct WeatherResult {
    bool ok = false;
    std::string message;
};

struct WorldStatus {
    bool valid = false;
    int weather_idx = 0;            // 0..kWeatherTypeCount-1
    bool weather_forced = false;
    bool weather_frozen = false;
    int rain_idx = 0;               // 0..kRainPresetCount-1
    int wind_idx = 0;               // 0..kWindPresetCount-1
    int wetness_idx = 0;            // 0..kWetnessPresetCount-1
    int snow_idx = 0;               // 0..kSnowPresetCount-1
    int time_preset_idx = 1;        // 0..kTimePresetCount-1
    bool time_frozen = false;
    int hour = 12;
    int minute = 0;
};

constexpr int kWeatherTypeCount   = 33;
constexpr int kRainPresetCount    = 6;
constexpr int kWindPresetCount    = 6;
constexpr int kWetnessPresetCount = 5;
constexpr int kSnowPresetCount    = 6;
constexpr int kTimePresetCount    = 7;

bool bind(uintptr_t image_base, std::string* err = nullptr);
bool is_bound();
bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report = nullptr);

const char* weather_type_label(int idx);
const char* weather_type_id(int idx);
const char* rain_preset_label(int idx);
const char* wind_preset_label(int idx);
const char* wetness_preset_label(int idx);
const char* snow_preset_label(int idx);
const char* time_preset_label(int idx);

WorldStatus read_status();
WorldStatus get_cached_status();

WeatherResult apply_weather(int type_idx);
WeatherResult set_weather_frozen(bool frozen);
WeatherResult release_weather();
WeatherResult apply_rain_preset(int idx);
WeatherResult apply_wind_preset(int idx);
WeatherResult apply_wetness_preset(int idx);
WeatherResult apply_snow_preset(int idx);
WeatherResult trigger_lightning();
WeatherResult apply_time_preset(int idx);
WeatherResult set_time_frozen(bool frozen);

} // namespace mm::weather
