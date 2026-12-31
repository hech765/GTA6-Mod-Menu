#include "script_dispatch.hpp"
#include "seh_guard.hpp"

#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

namespace mm::dispatch {
namespace {

// GTA VI 1.0.2.1 ScriptVmRun body (0x143DE2550):
// Entered on the script thread with TLS+0x1478 already set to the active scrThread*.
// Exact 19-byte prologue (8 pushes + sub rsp, 0x4D8), zero RIP-relative operands, 1 arg (rcx).
constexpr uintptr_t kScriptVmRunBodyRva = 0x03DE2550u;
constexpr size_t    kPatchLen           = 19;
constexpr uint8_t   kScriptVmRunSig[kPatchLen] = {
    0x41, 0x57,                         // push r15
    0x41, 0x56,                         // push r14
    0x41, 0x55,                         // push r13
    0x41, 0x54,                         // push r12
    0x56,                               // push rsi
    0x57,                               // push rdi
    0x55,                               // push rbp
    0x53,                               // push rbx
    0x48, 0x81, 0xEC, 0xD8, 0x04, 0x00, 0x00 // sub rsp, 0x4D8
};

constexpr uint64_t kHookMagic = 0x314B4349544D4D47ULL; // "GMMTICK1"

struct HookBlock {
    uint64_t magic;
    uint64_t target;
    void* volatile callback;     // void (__fastcall*)()
    volatile LONG pending_flag;  // fast-path: 0 when idle -> 1 cmp + taken je (~1 ns)
    volatile LONG busy;          // active threads inside callback
    uint32_t installed;
    uint8_t saved[24];
    uint64_t tramp_addr;
    RUNTIME_FUNCTION rf;
    uint8_t unwind[12];
    uint8_t stub[0x80];
    uint8_t tramp[0x40];
};

HookBlock* g_hook = nullptr;
std::atomic<DWORD> g_script_tid{0};
std::atomic<uint64_t> g_ticks{0};
std::atomic<bool> g_tick_active{false};
std::atomic<bool> g_fast_tick{false};
std::atomic<void(*)()> g_tick_cb{nullptr};
std::atomic<bool> g_has_queued_tasks{false};
std::atomic<ULONGLONG> g_next_periodic_ms{0};
std::atomic_flag g_dispatch_guard = ATOMIC_FLAG_INIT;

struct QueuedTask {
    std::function<void()> fn;
    HANDLE done_event = nullptr;
    bool ran = false;
};

std::mutex g_queue_mu;
std::vector<QueuedTask*> g_queue;

void update_pending_flag_locked() {
    g_has_queued_tasks.store(!g_queue.empty(), std::memory_order_release);
    if (!g_hook) return;
    bool need = !g_queue.empty() || g_tick_active.load(std::memory_order_relaxed);
    InterlockedExchange(&g_hook->pending_flag, need ? 1L : 0L);
}

void __fastcall on_script_tick() {
    // Ultra-fast lock-free throttle: when no synchronous UI task is queued, skip mutex + SEH
    // on ~99.8% of the 2,000+ ScriptVmRun calls/sec (~0% CPU, zero lock contention).
    const bool has_tasks = g_has_queued_tasks.load(std::memory_order_acquire);
    if (!has_tasks) {
        if (!g_tick_active.load(std::memory_order_relaxed)) return;
        const ULONGLONG now = GetTickCount64();
        if (now < g_next_periodic_ms.load(std::memory_order_relaxed)) return;
    }

    // Only one thread drains work at a time (never block other script threads)
    if (g_dispatch_guard.test_and_set(std::memory_order_acquire)) return;

    g_script_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    g_ticks.fetch_add(1, std::memory_order_relaxed);

    // Drain any queued synchronous tasks from UI thread (only locks mutex when actually queued)
    if (g_has_queued_tasks.load(std::memory_order_acquire)) {
        std::vector<QueuedTask*> batch;
        {
            std::lock_guard<std::mutex> lk(g_queue_mu);
            if (!g_queue.empty()) {
                batch.swap(g_queue);
                g_has_queued_tasks.store(false, std::memory_order_release);
            }
        }
        for (QueuedTask* t : batch) {
            if (t && t->fn) {
                seh::run_guarded([&] { t->fn(); });
                t->ran = true;
            }
            if (t && t->done_event) SetEvent(t->done_event);
        }
        if (!batch.empty()) {
            std::lock_guard<std::mutex> lk(g_queue_mu);
            update_pending_flag_locked();
        }
    }

    // Optional lightweight periodic tick (200 ms normal, 16 ms ONLY for frame-sensitive toggles)
    if (g_tick_active.load(std::memory_order_relaxed)) {
        const ULONGLONG now = GetTickCount64();
        if (now >= g_next_periodic_ms.load(std::memory_order_relaxed)) {
            const DWORD interval = g_fast_tick.load(std::memory_order_relaxed) ? 16u : 200u;
            g_next_periodic_ms.store(now + interval, std::memory_order_relaxed);
            auto cb = g_tick_cb.load(std::memory_order_acquire);
            if (cb) {
                seh::run_guarded([&] { cb(); });
            }
        }
    }

    g_dispatch_guard.clear(std::memory_order_release);
}

void emit_bytes(uint8_t*& p, std::initializer_list<uint8_t> bs) {
    for (uint8_t b : bs) *p++ = b;
}

void emit_rel32(uint8_t*& p, const volatile void* target) {
    int32_t r = static_cast<int32_t>(
        reinterpret_cast<intptr_t>(const_cast<void*>(target)) - reinterpret_cast<intptr_t>(p + 4));
    std::memcpy(p, &r, 4);
    p += 4;
}

void build_hook_block(HookBlock* h, uintptr_t target) {
    std::memset(h, 0, sizeof(*h));
    h->magic = kHookMagic;
    h->target = target;
    std::memcpy(h->saved, reinterpret_cast<const void*>(target), kPatchLen);

    // Trampoline: original 19-byte prologue + jmp [rip+0] -> target + 19
    uint8_t* t = h->tramp;
    std::memcpy(t, h->saved, kPatchLen);
    t += kPatchLen;
    emit_bytes(t, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});
    uint64_t resume_addr = target + kPatchLen;
    std::memcpy(t, &resume_addr, 8);
    h->tramp_addr = reinterpret_cast<uint64_t>(h->tramp);

    // Stub:
    //   push rbx; push rsi; sub rsp, 0x28
    //   call qword ptr [rip + tramp_addr]   ; runs original ScriptVmRun(rcx)
    //   mov rsi, rax                        ; preserve return value
    //   cmp dword ptr [rip + pending_flag], 0
    //   je .done                            ; <-- 0% idle fast path (~1 ns)
    //   lock inc dword ptr [rip + busy]
    //   mov rax, qword ptr [rip + callback]
    //   test rax, rax
    //   jz .dec
    //   call rax
    // .dec:
    //   lock dec dword ptr [rip + busy]
    // .done:
    //   mov rax, rsi
    //   add rsp, 0x28; pop rsi; pop rbx; ret
    uint8_t* p = h->stub;
    emit_bytes(p, {0x53, 0x56, 0x48, 0x83, 0xEC, 0x28}); // push rbx; push rsi; sub rsp, 28h
    emit_bytes(p, {0xFF, 0x15});
    emit_rel32(p, &h->tramp_addr);
    emit_bytes(p, {0x48, 0x89, 0xC6});                   // mov rsi, rax
    emit_bytes(p, {0x83, 0x3D});                         // cmp dword ptr [rip+disp32], 0
    int32_t disp_pf = static_cast<int32_t>(
        reinterpret_cast<intptr_t>(const_cast<LONG*>(&h->pending_flag)) - reinterpret_cast<intptr_t>(p + 5));
    std::memcpy(p, &disp_pf, 4);
    p += 4;
    *p++ = 0x00;

    // je .done (rel8 patched after emitting slow path)
    *p++ = 0x74;
    uint8_t* je_patch = p++;

    // Slow path
    emit_bytes(p, {0xF0, 0xFF, 0x05});                   // lock inc [busy]
    emit_rel32(p, &h->busy);
    emit_bytes(p, {0x48, 0x8B, 0x05});                   // mov rax, [callback]
    emit_rel32(p, &h->callback);
    emit_bytes(p, {0x48, 0x85, 0xC0, 0x74, 0x02, 0xFF, 0xD0}); // test rax,rax; jz +2; call rax
    emit_bytes(p, {0xF0, 0xFF, 0x0D});                   // lock dec [busy]
    emit_rel32(p, &h->busy);

    // Patch je rel8 target -> .done
    *je_patch = static_cast<uint8_t>(p - (je_patch + 1));

    // .done
    emit_bytes(p, {0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3});

    // Unwind info (push rbx, push rsi, sub rsp 0x28) so SEH/VEH can unwind through stub cleanly
    const uint8_t uw[12] = {0x01, 0x06, 0x03, 0x00, 0x06, 0x42, 0x02, 0x60, 0x01, 0x30, 0x00, 0x00};
    std::memcpy(h->unwind, uw, sizeof(uw));

    uintptr_t base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData   = static_cast<DWORD>(reinterpret_cast<uintptr_t>(h->unwind) - base);
}

int atomic_patch_code(uintptr_t target, const uint8_t* patch, size_t len) {
    HANDLE threads[1024]{};
    bool held[1024]{};
    int count = 0;

    DWORD pid = GetCurrentProcessId();
    DWORD me  = GetCurrentThreadId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;

    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != me && count < 1024) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                if (h) threads[count++] = h;
            }
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);

    int res = 0;
    for (int i = 0; i < count; ++i) {
        held[i] = (SuspendThread(threads[i]) != static_cast<DWORD>(-1));
    }
    for (int i = 0; i < count && res == 0; ++i) {
        if (!held[i]) continue;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(threads[i], &ctx) && ctx.Rip >= target && ctx.Rip < target + len) {
            res = -2; // retry when thread leaves prologue
        }
    }
    if (res == 0) {
        DWORD old_prot = 0;
        if (VirtualProtect(reinterpret_cast<void*>(target), len, PAGE_EXECUTE_READWRITE, &old_prot)) {
            std::memcpy(reinterpret_cast<void*>(target), patch, len);
            VirtualProtect(reinterpret_cast<void*>(target), len, old_prot, &old_prot);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), len);
            res = 1;
        } else {
            res = -3;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (held[i]) ResumeThread(threads[i]);
        CloseHandle(threads[i]);
    }
    return res == 1 ? count : res;
}

HookBlock* find_existing_hook(uintptr_t target) {
    char env[40]{};
    if (!GetEnvironmentVariableA("GTA6MM_SCRIPT_HOOK", env, sizeof(env))) return nullptr;
    uintptr_t addr = static_cast<uintptr_t>(std::strtoull(env, nullptr, 16));
    if (addr < 0x10000u) return nullptr;
    HookBlock probe{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), &probe, sizeof(probe), &got) ||
        got != sizeof(probe) || probe.magic != kHookMagic || probe.target != target) {
        return nullptr;
    }
    return reinterpret_cast<HookBlock*>(addr);
}

void build_jump_bytes(const HookBlock* h, uint8_t out[kPatchLen]) {
    std::memset(out, 0x90, kPatchLen);
    out[0] = 0xFF;
    out[1] = 0x25;
    out[2] = out[3] = out[4] = out[5] = 0;
    uint64_t to = reinterpret_cast<uint64_t>(h->stub);
    std::memcpy(out + 6, &to, 8);
}

} // namespace

bool install(uintptr_t image_base, std::string* status) {
    if (!image_base) {
        if (status) *status = "null image base";
        return false;
    }
    uintptr_t target = image_base + kScriptVmRunBodyRva;

    // Reuse existing stub if hot-reloaded
    if (!g_hook) g_hook = find_existing_hook(target);
    if (g_hook && g_hook->installed) {
        uint8_t want[kPatchLen]{}, now[kPatchLen]{};
        build_jump_bytes(g_hook, want);
        SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(target), now, kPatchLen, &got) &&
            got == kPatchLen && std::memcmp(now + 5, want + 5, kPatchLen - 5) == 0) {
            InterlockedExchangePointer(&g_hook->callback, reinterpret_cast<void*>(&on_script_tick));
            if (status) *status = "reattached to script-thread hook";
            Logger::write("dispatch: reattached to existing script-thread hook at 0x%llX",
                          static_cast<unsigned long long>(target));
            return true;
        }
        g_hook = nullptr;
    }

    // Verify exact original 19-byte prologue before patching
    uint8_t cur[kPatchLen]{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(target), cur, kPatchLen, &got) ||
        got != kPatchLen || std::memcmp(cur, kScriptVmRunSig, kPatchLen) != 0) {
        if (status) *status = "prologue mismatch (another hook present); using SEH fallback";
        Logger::write("dispatch: ScriptVmRun prologue at 0x%llX differs; falling back to SEH direct calls",
                      static_cast<unsigned long long>(target));
        return false;
    }

    auto* h = static_cast<HookBlock*>(
        VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!h) {
        if (status) *status = "VirtualAlloc failed";
        return false;
    }

    build_hook_block(h, target);
    InterlockedExchangePointer(&h->callback, reinterpret_cast<void*>(&on_script_tick));
    FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
    RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h));

    char env[40]{};
    std::snprintf(env, sizeof(env), "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
    SetEnvironmentVariableA("GTA6MM_SCRIPT_HOOK", env);

    uint8_t jmp[kPatchLen]{};
    build_jump_bytes(h, jmp);

    int r = -2;
    for (int tries = 0; tries < 25 && r == -2; ++tries) {
        r = atomic_patch_code(target, jmp, kPatchLen);
        if (r == -2) Sleep(5);
    }
    if (r < 0) {
        if (status) *status = "failed to patch ScriptVmRun; using SEH fallback";
        Logger::write("dispatch: patch failed (%d); using SEH direct calls", r);
        return false;
    }

    h->installed = 1;
    g_hook = h;
    if (status) *status = "script-thread hook installed";
    Logger::write("dispatch: script-thread hook installed at 0x%llX (stub 0x%llX, %d threads paused)",
                  static_cast<unsigned long long>(target),
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h->stub)), r);
    return true;
}

void uninstall() {
    g_tick_active.store(false, std::memory_order_release);
    g_tick_cb.store(nullptr, std::memory_order_release);

    if (g_hook) {
        InterlockedExchange(&g_hook->pending_flag, 0L);
        InterlockedExchangePointer(&g_hook->callback, nullptr);
        for (int i = 0; i < 2000 && g_hook->busy > 0; ++i) Sleep(1);
    }
    // Wake any waiter cleanly
    std::lock_guard<std::mutex> lk(g_queue_mu);
    for (QueuedTask* t : g_queue) {
        if (t && t->done_event) SetEvent(t->done_event);
    }
    g_queue.clear();
}

bool is_hooked() {
    return g_hook != nullptr && g_hook->installed != 0;
}

bool is_on_script_thread() {
    DWORD stid = g_script_tid.load(std::memory_order_relaxed);
    return stid != 0 && GetCurrentThreadId() == stid;
}

uint64_t tick_count() {
    return g_ticks.load(std::memory_order_relaxed);
}

bool run_sync(std::function<void()> fn, DWORD timeout_ms) {
    if (!fn) return true;
    if (!is_hooked() || is_on_script_thread()) {
        seh::run_guarded([&] { fn(); });
        return true;
    }

    QueuedTask task{};
    task.fn = std::move(fn);
    task.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!task.done_event) {
        seh::run_guarded([&] { task.fn(); });
        return true;
    }

    {
        std::lock_guard<std::mutex> lk(g_queue_mu);
        g_queue.push_back(&task);
        update_pending_flag_locked();
    }

    DWORD wait = WaitForSingleObject(task.done_event, timeout_ms);
    if (wait != WAIT_OBJECT_0) {
        // Script thread didn't tick in time (title screen / pause / loading): remove cleanly
        std::lock_guard<std::mutex> lk(g_queue_mu);
        auto it = std::find(g_queue.begin(), g_queue.end(), &task);
        if (it != g_queue.end()) {
            g_queue.erase(it);
            update_pending_flag_locked();
        }
    }

    bool ran = task.ran;
    CloseHandle(task.done_event);
    return ran;
}

void set_tick_callback(void (*fn)()) {
    g_tick_cb.store(fn, std::memory_order_release);
}

void set_tick_active(bool active) {
    g_tick_active.store(active, std::memory_order_release);
    if (active) g_next_periodic_ms.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(g_queue_mu);
    update_pending_flag_locked();
}

void set_fast_tick(bool fast) {
    g_fast_tick.store(fast, std::memory_order_release);
    if (fast) g_next_periodic_ms.store(0, std::memory_order_relaxed);
}

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report) {
    std::ifstream f(exe_path, std::ios::binary);
    if (!f) {
        if (report) *report = "cannot open executable";
        return false;
    }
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
    f.read(reinterpret_cast<char*>(secs.data()),
           static_cast<std::streamsize>(secs.size() * sizeof(IMAGE_SECTION_HEADER)));

    uint32_t foff = 0;
    bool mapped = false;
    for (const auto& s : secs) {
        uint32_t span = std::max(s.Misc.VirtualSize, s.SizeOfRawData);
        if (kScriptVmRunBodyRva >= s.VirtualAddress && kScriptVmRunBodyRva < s.VirtualAddress + span) {
            foff = s.PointerToRawData + static_cast<uint32_t>(kScriptVmRunBodyRva - s.VirtualAddress);
            mapped = true;
            break;
        }
    }
    if (!mapped) {
        if (report) *report = "unmapped ScriptVmRun RVA";
        return false;
    }
    uint8_t buf[kPatchLen]{};
    f.seekg(foff);
    f.read(reinterpret_cast<char*>(buf), kPatchLen);
    if (std::memcmp(buf, kScriptVmRunSig, kPatchLen) != 0) {
        if (report) *report = "mismatch at ScriptVmRun (0x03DE2550)";
        return false;
    }
    if (report) *report = "dispatch: 1/1 ScriptVmRun 19-byte prologue matches 1.0.2.1";
    return true;
}

} // namespace mm::dispatch
