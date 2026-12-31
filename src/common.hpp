#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace mm {

inline std::filesystem::path module_dir(HMODULE mod) {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = GetModuleFileNameW(mod, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0) return std::filesystem::current_path();
    return std::filesystem::path(buf).parent_path();
}

inline std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return {};
    std::wstring out(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), need);
    return out;
}

inline std::string to_lower_ascii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

inline std::string trim_ascii(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

inline uint64_t rotl64(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

inline uint64_t fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

// GTA VI 64-bit model key: low 64 bits of MurmurHash3_x64_128(seed = 0) on lowercase ASCII name.
inline uint64_t model_key(const std::string& name) {
    const std::string s = to_lower_ascii(trim_ascii(name));
    if (s.empty()) return 0;
    const auto* data = reinterpret_cast<const uint8_t*>(s.data());
    const size_t len = s.size();
    const size_t nblocks = len / 16;

    uint64_t h1 = 0, h2 = 0;
    constexpr uint64_t c1 = 0x87c37b91114253d5ULL;
    constexpr uint64_t c2 = 0x4cf5ad432745937fULL;

    for (size_t i = 0; i < nblocks; ++i) {
        uint64_t k1 = 0, k2 = 0;
        std::memcpy(&k1, data + i * 16, 8);
        std::memcpy(&k2, data + i * 16 + 8, 8);
        k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = rotl64(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729ULL;
        k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = rotl64(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5ULL;
    }

    const uint8_t* tail = data + nblocks * 16;
    uint64_t k1 = 0, k2 = 0;
    switch (len & 15) {
        case 15: k2 ^= static_cast<uint64_t>(tail[14]) << 48; [[fallthrough]];
        case 14: k2 ^= static_cast<uint64_t>(tail[13]) << 40; [[fallthrough]];
        case 13: k2 ^= static_cast<uint64_t>(tail[12]) << 32; [[fallthrough]];
        case 12: k2 ^= static_cast<uint64_t>(tail[11]) << 24; [[fallthrough]];
        case 11: k2 ^= static_cast<uint64_t>(tail[10]) << 16; [[fallthrough]];
        case 10: k2 ^= static_cast<uint64_t>(tail[9])  << 8;  [[fallthrough]];
        case 9:  k2 ^= static_cast<uint64_t>(tail[8]);
                 k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2; [[fallthrough]];
        case 8:  k1 ^= static_cast<uint64_t>(tail[7])  << 56; [[fallthrough]];
        case 7:  k1 ^= static_cast<uint64_t>(tail[6])  << 48; [[fallthrough]];
        case 6:  k1 ^= static_cast<uint64_t>(tail[5])  << 40; [[fallthrough]];
        case 5:  k1 ^= static_cast<uint64_t>(tail[4])  << 32; [[fallthrough]];
        case 4:  k1 ^= static_cast<uint64_t>(tail[3])  << 24; [[fallthrough]];
        case 3:  k1 ^= static_cast<uint64_t>(tail[2])  << 16; [[fallthrough]];
        case 2:  k1 ^= static_cast<uint64_t>(tail[1])  << 8;  [[fallthrough]];
        case 1:  k1 ^= static_cast<uint64_t>(tail[0]);
                 k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1;
        default: break;
    }

    h1 ^= static_cast<uint64_t>(len);
    h2 ^= static_cast<uint64_t>(len);
    h1 += h2;
    h2 += h1;
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    h1 += h2;
    return h1;
}

inline bool parse_hex_u64(const std::string& raw, uint64_t& out) {
    std::string s = trim_ascii(raw);
    if (s.size() < 3 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return false;
    uint64_t v = 0;
    for (size_t i = 2; i < s.size(); ++i) {
        char c = s[i];
        uint64_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint64_t>(10 + (c - 'a'));
        else if (c >= 'A' && c <= 'F') d = static_cast<uint64_t>(10 + (c - 'A'));
        else return false;
        v = (v << 4) | d;
    }
    out = v;
    return v != 0;
}

inline std::string format_money(int64_t amount) {
    bool neg = amount < 0;
    uint64_t abs_val = neg ? static_cast<uint64_t>(-(amount + 1)) + 1ULL
                           : static_cast<uint64_t>(amount);
    std::string digits = std::to_string(abs_val);
    std::string with_commas;
    with_commas.reserve(digits.size() + digits.size() / 3 + 2);
    size_t len = digits.size();
    for (size_t i = 0; i < len; ++i) {
        if (i > 0 && ((len - i) % 3 == 0)) with_commas.push_back(',');
        with_commas.push_back(digits[i]);
    }
    return (neg ? "-$" : "$") + with_commas;
}

inline bool parse_positive_amount(const std::string& s, int64_t& out) {
    if (s.empty() || s.size() > 14) return false;
    int64_t v = 0;
    bool any = false;
    for (char c : s) {
        if (c == ',' || c == '_' || c == ' ' || c == '$') continue;
        if (c < '0' || c > '9') return false;
        any = true;
        int d = c - '0';
        if (v > (999999999LL - d) / 10) {
            v = 999999999LL;
        } else {
            v = v * 10 + d;
        }
    }
    if (!any || v < 1) return false;
    out = v;
    return true;
}

class Logger {
public:
    static void init(const std::filesystem::path& path) {
        std::lock_guard<std::mutex> lk(mu());
        if (file()) {
            std::fclose(file());
            file() = nullptr;
        }
        file() = _wfopen(path.c_str(), L"wb");
        if (file()) {
            std::setvbuf(file(), nullptr, _IOLBF, 0);
        }
    }

    static void close() {
        std::lock_guard<std::mutex> lk(mu());
        if (file()) {
            std::fclose(file());
            file() = nullptr;
        }
    }

    static void write(const char* fmt, ...) {
        std::lock_guard<std::mutex> lk(mu());
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char msg[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(msg, sizeof(msg), fmt, ap);
        va_end(ap);
        if (file()) {
            std::fprintf(file(), "%02u:%02u:%02u.%03u %s\n",
                         st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
            std::fflush(file());
        }
    }

private:
    static std::mutex& mu() {
        static std::mutex m;
        return m;
    }
    static FILE*& file() {
        static FILE* f = nullptr;
        return f;
    }
};

struct Config {
    int toggle_vk = VK_F4;
    std::string toggle_key_label = "F4";
    bool gamepad_toggle = true;          // RB + D-Pad Up
    bool allow_over_wallet_cap = false;  // Wallet cap is $20,000 by default (game shop limit)
    bool allow_direct_bank_lower = true; // Allow lowering bank directly (save/reload to sync)
    float spawn_distance_car = 6.0f;     // Meters ahead for cars/bikes
    float spawn_distance_large = 9.5f;   // Meters ahead for planes/helis/boats/trucks
    int64_t quick_add_1 = 1000;
    int64_t quick_add_2 = 5000;
    int64_t quick_add_3 = 10000;
    int64_t quick_add_4 = 100000;
    int64_t quick_add_5 = 1000000;
};

inline int parse_vk_name(const std::string& raw, std::string& label_out) {
    std::string s;
    for (char c : raw) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            s.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (s.empty()) return 0;
    label_out = s;
    if (s.size() >= 2 && s[0] == 'F') {
        int n = std::atoi(s.c_str() + 1);
        if (n >= 1 && n <= 12) return VK_F1 + (n - 1);
    }
    if (s == "INSERT" || s == "INS") return VK_INSERT;
    if (s == "DELETE" || s == "DEL") return VK_DELETE;
    if (s == "HOME") return VK_HOME;
    if (s == "END") return VK_END;
    if (s == "PGUP" || s == "PAGEUP") return VK_PRIOR;
    if (s == "PGDN" || s == "PAGEDOWN") return VK_NEXT;
    if (s == "MULTIPLY" || s == "NUM*") return VK_MULTIPLY;
    if (s == "DIVIDE" || s == "NUM/") return VK_DIVIDE;
    if (s.size() == 1 && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= '0' && s[0] <= '9'))) {
        return static_cast<int>(s[0]);
    }
    return 0;
}

inline bool parse_bool_str(const std::string& raw, bool fallback) {
    std::string s = to_lower_ascii(trim_ascii(raw));
    if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    return fallback;
}

inline Config load_or_create_config(const std::filesystem::path& ini_path) {
    Config cfg{};
    if (!std::filesystem::exists(ini_path)) {
        std::ofstream out(ini_path, std::ios::binary);
        if (out) {
            out << "# GTA VI Mod Menu (Vehicle Spawner + Money Manager)\n"
                << "# Place gta6_mod_menu.asi and gta6_mod_menu.ini in your VODKA\\mods folder.\n\n"
                << "[controls]\n"
                << "# Key to open/close the in-game Mod Menu (e.g. F4, F3, Insert, Num*)\n"
                << "toggle_key = F4\n"
                << "# Hold RB + D-Pad Up on controller to open/close the menu\n"
                << "gamepad_toggle = true\n\n"
                << "[vehicles]\n"
                << "# Spawn distance in front of the player (in meters)\n"
                << "spawn_distance_car = 6.0\n"
                << "spawn_distance_large = 9.5\n\n"
                << "[money]\n"
                << "# GTA VI caps pocket wallet cash at $20,000 (shops reject purchases above $20,000).\n"
                << "# Keep false to stay safe; use Bank (BuckMe) for large balances up to $999,999,999.\n"
                << "allow_over_wallet_cap = false\n"
                << "# Allow lowering Bank (BuckMe) directly (save & reload after lowering to resync).\n"
                << "allow_direct_bank_lower = true\n";
        }
        return cfg;
    }

    std::ifstream in(ini_path);
    std::string line;
    while (std::getline(in, line)) {
        auto hash = line.find_first_of("#;");
        if (hash != std::string::npos) line.resize(hash);
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = to_lower_ascii(trim_ascii(line.substr(0, eq)));
        std::string val = trim_ascii(line.substr(eq + 1));

        if (key == "toggle_key") {
            std::string lbl;
            int vk = parse_vk_name(val, lbl);
            if (vk != 0) {
                cfg.toggle_vk = vk;
                cfg.toggle_key_label = lbl;
            }
        } else if (key == "gamepad_toggle") {
            cfg.gamepad_toggle = parse_bool_str(val, cfg.gamepad_toggle);
        } else if (key == "allow_over_wallet_cap") {
            cfg.allow_over_wallet_cap = parse_bool_str(val, cfg.allow_over_wallet_cap);
        } else if (key == "allow_direct_bank_lower") {
            cfg.allow_direct_bank_lower = parse_bool_str(val, cfg.allow_direct_bank_lower);
        } else if (key == "spawn_distance_car") {
            float f = std::strtof(val.c_str(), nullptr);
            if (f >= 2.5f && f <= 25.0f) cfg.spawn_distance_car = f;
        } else if (key == "spawn_distance_large") {
            float f = std::strtof(val.c_str(), nullptr);
            if (f >= 4.0f && f <= 35.0f) cfg.spawn_distance_large = f;
        }
    }
    return cfg;
}

} // namespace mm
