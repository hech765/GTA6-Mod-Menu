#pragma once

#include "common.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace mm::dispatch {

bool install(uintptr_t image_base, std::string* status = nullptr);
void uninstall();

bool is_hooked();
bool is_on_script_thread();
uint64_t tick_count();

// Executes `fn` synchronously on GTA VI's script thread (or directly if already on it,
// or via SEH fallback if hook wasn't installed). Returns false only if hooked but the
// script thread did not tick within timeout_ms (e.g., title screen / paused).
bool run_sync(std::function<void()> fn, DWORD timeout_ms = 350);

// Optional lightweight per-tick callback on the script thread (used ONLY while an active
// toggle or async action needs it; costs 0 CPU when inactive).
void set_tick_callback(void (*fn)());
void set_tick_active(bool active);
void set_fast_tick(bool fast);

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report = nullptr);

} // namespace mm::dispatch
