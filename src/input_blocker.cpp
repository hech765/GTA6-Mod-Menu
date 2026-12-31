#include "input_blocker.hpp"

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace mm::input {
namespace {

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetRawInputDataFn  = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using XInputGetStateFn   = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

struct IatBackup {
    void** slot = nullptr;
    void*  orig = nullptr;
};

std::mutex g_mu;
std::vector<IatBackup> g_iat_backups;
std::atomic<bool> g_blocked{false};
std::atomic<bool> g_installed{false};

std::atomic<GetAsyncKeyStateFn> g_orig_async_key{nullptr};
std::atomic<GetRawInputDataFn>  g_orig_raw_input{nullptr};
std::atomic<XInputGetStateFn>   g_orig_xinput{nullptr};

std::atomic<HWND> g_cached_hwnd{nullptr};
HWND g_hooked_hwnd = nullptr;
WNDPROC g_orig_wndproc = nullptr;

// Smart XInput state so we never hammer disconnected slots while driving
int g_active_pad_slot = -1;
ULONGLONG g_next_pad_probe_ms = 0;

SHORT WINAPI hook_get_async_key_state(int vk) {
    if (g_blocked.load(std::memory_order_relaxed)) {
        return 0;
    }
    auto fn = g_orig_async_key.load(std::memory_order_relaxed);
    return fn ? fn(vk) : 0;
}

UINT WINAPI hook_get_raw_input_data(HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader) {
    auto fn = g_orig_raw_input.load(std::memory_order_relaxed);
    if (!fn) return static_cast<UINT>(-1);
    UINT res = fn(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    if (g_blocked.load(std::memory_order_relaxed) && uiCommand == RID_INPUT && pData != nullptr &&
        res != static_cast<UINT>(-1) && res >= sizeof(RAWINPUTHEADER)) {
        auto* raw = reinterpret_cast<RAWINPUT*>(pData);
        if (raw->header.dwType == RIM_TYPEKEYBOARD && res >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) {
            raw->data.keyboard.VKey = 0;
            raw->data.keyboard.MakeCode = 0;
            raw->data.keyboard.Message = WM_NULL;
            raw->data.keyboard.Flags = RI_KEY_BREAK;
        } else if (raw->header.dwType == RIM_TYPEMOUSE && res >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
            raw->data.mouse.lLastX = 0;
            raw->data.mouse.lLastY = 0;
            raw->data.mouse.usButtonFlags = 0;
            raw->data.mouse.usButtonData = 0;
        }
    }
    return res;
}

DWORD WINAPI hook_xinput_get_state(DWORD user_index, XINPUT_STATE* state) {
    auto fn = g_orig_xinput.load(std::memory_order_relaxed);
    if (!fn) return ERROR_DEVICE_NOT_CONNECTED;
    DWORD rc = fn(user_index, state);
    if (rc == ERROR_SUCCESS && state && g_blocked.load(std::memory_order_relaxed)) {
        // Zero all inputs while keeping ERROR_SUCCESS so the game never pops "controller disconnected"
        std::memset(&state->Gamepad, 0, sizeof(state->Gamepad));
    }
    return rc;
}

LRESULT CALLBACK hook_game_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_blocked.load(std::memory_order_relaxed)) {
        switch (msg) {
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP:
            case WM_CHAR:
            case WM_SYSCHAR:
            case WM_DEADCHAR:
            case WM_SYSDEADCHAR:
            case WM_UNICHAR:
            case WM_INPUT:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
            case WM_RBUTTONDBLCLK:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONUP:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
                return 0;
            default:
                break;
        }
    }
    WNDPROC orig = g_orig_wndproc;
    if (orig) {
        return CallWindowProcW(orig, hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool is_valid_game_window(HWND hwnd, DWORD my_pid) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != my_pid) return false;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return false;
    return (rc.right - rc.left) >= 320 && (rc.bottom - rc.top) >= 200;
}

struct FindWinCtx {
    DWORD pid = 0;
    HWND best = nullptr;
    int64_t best_area = 0;
};

BOOL CALLBACK enum_game_win(HWND hwnd, LPARAM lparam) {
    auto* ctx = reinterpret_cast<FindWinCtx*>(lparam);
    if (!is_valid_game_window(hwnd, ctx->pid)) return TRUE;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    int64_t area = static_cast<int64_t>(rc.right - rc.left) * static_cast<int64_t>(rc.bottom - rc.top);
    if (area > ctx->best_area) {
        ctx->best_area = area;
        ctx->best = hwnd;
    }
    return TRUE;
}

HWND find_main_game_window() {
    DWORD my_pid = GetCurrentProcessId();
    HWND fg = GetForegroundWindow();
    if (is_valid_game_window(fg, my_pid)) {
        g_cached_hwnd.store(fg, std::memory_order_release);
        return fg;
    }
    HWND cached = g_cached_hwnd.load(std::memory_order_acquire);
    if (cached && IsWindow(cached) && is_valid_game_window(cached, my_pid)) {
        return cached;
    }
    FindWinCtx ctx{};
    ctx.pid = my_pid;
    EnumWindows(enum_game_win, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.best) g_cached_hwnd.store(ctx.best, std::memory_order_release);
    return ctx.best;
}

// Attach WndProc subclass ONLY while the menu is open (zero WndProc overhead during gameplay!)
void attach_wndproc_locked() {
    HWND hwnd = find_main_game_window();
    if (!hwnd) return;
    if (hwnd == g_hooked_hwnd && IsWindow(g_hooked_hwnd)) return;

    if (g_hooked_hwnd && g_orig_wndproc && IsWindow(g_hooked_hwnd)) {
        SetWindowLongPtrW(g_hooked_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_orig_wndproc));
    }
    g_hooked_hwnd = nullptr;
    g_orig_wndproc = nullptr;

    auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hook_game_wndproc)));
    if (prev && prev != &hook_game_wndproc) {
        g_hooked_hwnd = hwnd;
        g_orig_wndproc = prev;
    }
}

void detach_wndproc_locked() {
    if (g_hooked_hwnd && g_orig_wndproc && IsWindow(g_hooked_hwnd)) {
        SetWindowLongPtrW(g_hooked_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_orig_wndproc));
    }
    g_hooked_hwnd = nullptr;
    g_orig_wndproc = nullptr;
}

bool str_ieq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b))) return false;
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

XInputGetStateFn resolve_real_xinput() {
    auto existing = g_orig_xinput.load(std::memory_order_acquire);
    if (existing) return existing;
    for (const wchar_t* dll : { L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll" }) {
        HMODULE h = GetModuleHandleW(dll);
        if (!h) h = LoadLibraryW(dll);
        if (h) {
            auto p = reinterpret_cast<XInputGetStateFn>(GetProcAddress(h, "XInputGetState"));
            if (p) {
                g_orig_xinput.store(p, std::memory_order_release);
                return p;
            }
        }
    }
    return nullptr;
}

} // namespace

bool patch_module_iat(HMODULE mod, const char* dll_name, const char* func_name, void* hook_fn, void** orig_out) {
    if (!mod || !dll_name || !func_name || !hook_fn) return false;
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return false;

    auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    bool patched = false;
    for (; imp->Name != 0; ++imp) {
        const char* cur_dll = reinterpret_cast<const char*>(base + imp->Name);
        if (!str_ieq(cur_dll, dll_name)) continue;

        auto* orig_thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        auto* iat_thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);

        for (; orig_thunk->u1.AddressOfData != 0; ++orig_thunk, ++iat_thunk) {
            if (IMAGE_SNAP_BY_ORDINAL(orig_thunk->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig_thunk->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(ibn->Name), func_name) != 0) continue;

            void** slot = reinterpret_cast<void**>(&iat_thunk->u1.Function);
            if (*slot == hook_fn) return true;

            DWORD old_prot = 0;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_prot)) continue;
            void* prev = *slot;
            *slot = hook_fn;
            DWORD dummy = 0;
            VirtualProtect(slot, sizeof(void*), old_prot, &dummy);

            if (orig_out && !*orig_out) *orig_out = prev;
            g_iat_backups.push_back({slot, prev});
            patched = true;
        }
    }
    return patched;
}

void install() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_installed.load(std::memory_order_acquire)) return;

    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        g_orig_async_key.store(reinterpret_cast<GetAsyncKeyStateFn>(GetProcAddress(u32, "GetAsyncKeyState")), std::memory_order_release);
        g_orig_raw_input.store(reinterpret_cast<GetRawInputDataFn>(GetProcAddress(u32, "GetRawInputData")), std::memory_order_release);
    }
    resolve_real_xinput();

    HMODULE targets[2] = { GetModuleHandleW(nullptr), GetModuleHandleW(L"SDL3.dll") };
    int count = 0;
    for (HMODULE m : targets) {
        if (!m) continue;
        void* orig = nullptr;
        if (patch_module_iat(m, "user32.dll", "GetAsyncKeyState", reinterpret_cast<void*>(&hook_get_async_key_state), &orig)) ++count;
        if (patch_module_iat(m, "user32.dll", "GetRawInputData",  reinterpret_cast<void*>(&hook_get_raw_input_data),  &orig)) ++count;
        if (patch_module_iat(m, "xinput1_4.dll", "XInputGetState", reinterpret_cast<void*>(&hook_xinput_get_state), &orig)) ++count;
        if (patch_module_iat(m, "xinput1_3.dll", "XInputGetState", reinterpret_cast<void*>(&hook_xinput_get_state), &orig)) ++count;
        if (patch_module_iat(m, "xinput9_1_0.dll", "XInputGetState", reinterpret_cast<void*>(&hook_xinput_get_state), &orig)) ++count;
    }

    g_installed.store(true, std::memory_order_release);
    Logger::write("input: installed %d IAT input-blocker hooks (on-demand WndProc)", count);
}

void ensure_window_hooked() {
    // Only keep WndProc attached while blocked; otherwise just warm HWND cache cheaply
    if (g_blocked.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lk(g_mu);
        attach_wndproc_locked();
    }
}

void uninstall() {
    g_blocked.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_mu);
    detach_wndproc_locked();

    for (auto it = g_iat_backups.rbegin(); it != g_iat_backups.rend(); ++it) {
        DWORD old_prot = 0;
        if (VirtualProtect(it->slot, sizeof(void*), PAGE_READWRITE, &old_prot)) {
            *(it->slot) = it->orig;
            DWORD dummy = 0;
            VirtualProtect(it->slot, sizeof(void*), old_prot, &dummy);
        }
    }
    g_iat_backups.clear();
    g_installed.store(false, std::memory_order_release);
}

void set_blocked(bool blocked) {
    bool prev = g_blocked.exchange(blocked, std::memory_order_acq_rel);
    if (prev == blocked) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (blocked) {
        attach_wndproc_locked();
    } else {
        detach_wndproc_locked();
    }
}

bool is_blocked() {
    return g_blocked.load(std::memory_order_acquire);
}

SHORT raw_async_key_state(int vk) {
    auto fn = g_orig_async_key.load(std::memory_order_relaxed);
    if (fn) return fn(vk);
    return GetAsyncKeyState(vk);
}

DWORD raw_xinput_get_state(DWORD user_index, XINPUT_STATE* state) {
    auto fn = resolve_real_xinput();
    if (!fn) return ERROR_DEVICE_NOT_CONNECTED;
    return fn(user_index, state);
}

bool poll_active_gamepad(ULONGLONG now_ms, WORD& buttons_out) {
    buttons_out = 0;
    auto fn = resolve_real_xinput();
    if (!fn) return false;

    XINPUT_STATE st{};
    if (g_active_pad_slot >= 0) {
        if (fn(static_cast<DWORD>(g_active_pad_slot), &st) == ERROR_SUCCESS) {
            buttons_out = st.Gamepad.wButtons;
            return true;
        }
        g_active_pad_slot = -1;
        g_next_pad_probe_ms = now_ms + 4000;
        return false;
    }

    if (now_ms < g_next_pad_probe_ms) return false;
    g_next_pad_probe_ms = now_ms + 4000;

    for (DWORD i = 0; i < 4; ++i) {
        if (fn(i, &st) == ERROR_SUCCESS) {
            g_active_pad_slot = static_cast<int>(i);
            buttons_out = st.Gamepad.wButtons;
            return true;
        }
    }
    return false;
}

} // namespace mm::input
