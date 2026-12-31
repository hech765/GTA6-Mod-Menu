#pragma once

#include "common.hpp"
#include <xinput.h>

namespace mm::input {

// Install IAT hooks on the host executable (vodka.exe / SDL3.dll) and subclass
// the main game window WndProc so that when set_blocked(true) is active, NO
// keyboard, mouse, or controller input leaks through to the game.
void install();
void uninstall();

// Fast O(1) check when already hooked; attaches WndProc as soon as the game window appears.
void ensure_window_hooked();

void set_blocked(bool blocked);
bool is_blocked();

// Direct unhooked input queries for our own Mod Menu UI:
SHORT raw_async_key_state(int vk);
DWORD raw_xinput_get_state(DWORD user_index, XINPUT_STATE* state);

// Low-overhead gamepad poller: polls only the active connected slot, and only re-probes
// disconnected slots every 2 seconds so Windows XInput never causes HID polling stutter.
bool poll_active_gamepad(ULONGLONG now_ms, WORD& buttons_out);

// Patch a single module's IAT entry (also exposed for unit testing).
bool patch_module_iat(HMODULE mod, const char* dll_name, const char* func_name, void* hook_fn, void** orig_out);

} // namespace mm::input
