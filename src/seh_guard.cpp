#include "seh_guard.hpp"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>

namespace {

struct alignas(16) SehFrame {
    uint64_t rbx;        // +0x00
    uint64_t rbp;        // +0x08
    uint64_t rdi;        // +0x10
    uint64_t rsi;        // +0x18
    uint64_t r12;        // +0x20
    uint64_t r13;        // +0x28
    uint64_t r14;        // +0x30
    uint64_t r15;        // +0x38
    uint64_t rsp;        // +0x40
    uint64_t rip;        // +0x48
    uint8_t  xmm[160];   // +0x50 (xmm6..xmm15)
    volatile uint32_t active; // +0xF0
    volatile DWORD code;      // +0xF4
    SehFrame* prev;           // +0xF8
};

static_assert(offsetof(SehFrame, rbx) == 0x00);
static_assert(offsetof(SehFrame, rsp) == 0x40);
static_assert(offsetof(SehFrame, rip) == 0x48);
static_assert(offsetof(SehFrame, xmm) == 0x50);
static_assert(offsetof(SehFrame, active) == 0xF0);

// Native Win32 TLS slot (lock-free, zero MinGW emutls_mutex contention!)
std::atomic<DWORD> g_tls_slot{TLS_OUT_OF_INDEXES};

// On-demand VEH registration: ONLY installed during an active guarded_call()
// so while driving with the menu closed, ZERO exception handler is registered in vodka.exe!
std::mutex g_veh_mu;
PVOID g_veh_handle = nullptr;
int g_veh_refcount = 0;

DWORD ensure_tls_slot() {
    DWORD slot = g_tls_slot.load(std::memory_order_acquire);
    if (slot != TLS_OUT_OF_INDEXES) return slot;
    DWORD fresh = TlsAlloc();
    if (fresh == TLS_OUT_OF_INDEXES) return TLS_OUT_OF_INDEXES;
    DWORD expected = TLS_OUT_OF_INDEXES;
    if (!g_tls_slot.compare_exchange_strong(expected, fresh, std::memory_order_acq_rel)) {
        TlsFree(fresh);
        return expected;
    }
    return fresh;
}

LONG CALLBACK veh_handler(PEXCEPTION_POINTERS ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD slot = g_tls_slot.load(std::memory_order_relaxed);
    if (slot == TLS_OUT_OF_INDEXES) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    auto* f = static_cast<SehFrame*>(TlsGetValue(slot));
    if (!f || !f->active) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    bool is_hw_fault = (code == EXCEPTION_ACCESS_VIOLATION ||
                        code == EXCEPTION_IN_PAGE_ERROR ||
                        code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                        code == EXCEPTION_PRIV_INSTRUCTION ||
                        code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                        code == EXCEPTION_DATATYPE_MISALIGNMENT);
    if (!is_hw_fault) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    f->active = 0;
    f->code = code;

    CONTEXT* ctx = ep->ContextRecord;
    ctx->Rbx = f->rbx;
    ctx->Rbp = f->rbp;
    ctx->Rdi = f->rdi;
    ctx->Rsi = f->rsi;
    ctx->R12 = f->r12;
    ctx->R13 = f->r13;
    ctx->R14 = f->r14;
    ctx->R15 = f->r15;
    ctx->Rsp = f->rsp;
    ctx->Rip = f->rip;
    std::memcpy(&ctx->Xmm6, f->xmm, 160);
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct ScopedVeh {
    ScopedVeh() {
        std::lock_guard<std::mutex> lk(g_veh_mu);
        if (g_veh_refcount++ == 0 && !g_veh_handle) {
            g_veh_handle = AddVectoredExceptionHandler(1, veh_handler);
        }
    }
    ~ScopedVeh() {
        std::lock_guard<std::mutex> lk(g_veh_mu);
        if (--g_veh_refcount == 0 && g_veh_handle) {
            RemoveVectoredExceptionHandler(g_veh_handle);
            g_veh_handle = nullptr;
        }
    }
};

extern "C" int mm_seh_invoke_asm(void (*fn)(void*), void* arg, SehFrame* frame);

asm(
    ".text\n"
    ".globl mm_seh_invoke_asm\n"
    ".def mm_seh_invoke_asm; .scl 2; .type 32; .endef\n"
    "mm_seh_invoke_asm:\n"
    "  movq %rbx, 0x00(%r8)\n"
    "  movq %rbp, 0x08(%r8)\n"
    "  movq %rdi, 0x10(%r8)\n"
    "  movq %rsi, 0x18(%r8)\n"
    "  movq %r12, 0x20(%r8)\n"
    "  movq %r13, 0x28(%r8)\n"
    "  movq %r14, 0x30(%r8)\n"
    "  movq %r15, 0x38(%r8)\n"
    "  movdqu %xmm6,  0x50(%r8)\n"
    "  movdqu %xmm7,  0x60(%r8)\n"
    "  movdqu %xmm8,  0x70(%r8)\n"
    "  movdqu %xmm9,  0x80(%r8)\n"
    "  movdqu %xmm10, 0x90(%r8)\n"
    "  movdqu %xmm11, 0xA0(%r8)\n"
    "  movdqu %xmm12, 0xB0(%r8)\n"
    "  movdqu %xmm13, 0xC0(%r8)\n"
    "  movdqu %xmm14, 0xD0(%r8)\n"
    "  movdqu %xmm15, 0xE0(%r8)\n"
    "  movq %r8, %r12\n"
    "  subq $0x28, %rsp\n"
    "  movq %rsp, 0x40(%r12)\n"
    "  leaq .Lmm_seh_fault(%rip), %rax\n"
    "  movq %rax, 0x48(%r12)\n"
    "  movl $1, 0xF0(%r12)\n"
    "  movq %rcx, %rax\n"
    "  movq %rdx, %rcx\n"
    "  call *%rax\n"
    "  movl $0, 0xF0(%r12)\n"
    "  addq $0x28, %rsp\n"
    "  movq 0x00(%r12), %rbx\n"
    "  movq 0x08(%r12), %rbp\n"
    "  movq 0x10(%r12), %rdi\n"
    "  movq 0x18(%r12), %rsi\n"
    "  movq 0x30(%r12), %r14\n"
    "  movq 0x38(%r12), %r15\n"
    "  movq 0x28(%r12), %r13\n"
    "  movq 0x20(%r12), %r12\n"
    "  movl $1, %eax\n"
    "  ret\n"
    ".Lmm_seh_fault:\n"
    "  addq $0x28, %rsp\n"
    "  xorl %eax, %eax\n"
    "  ret\n"
);

} // namespace

namespace mm::seh {

void install_handler() {
    ensure_tls_slot();
}

void uninstall_handler() {
    {
        std::lock_guard<std::mutex> lk(g_veh_mu);
        if (g_veh_handle) {
            RemoveVectoredExceptionHandler(g_veh_handle);
            g_veh_handle = nullptr;
        }
        g_veh_refcount = 0;
    }
    DWORD slot = g_tls_slot.exchange(TLS_OUT_OF_INDEXES, std::memory_order_acq_rel);
    if (slot != TLS_OUT_OF_INDEXES) {
        TlsFree(slot);
    }
}

bool guarded_call(void (*fn)(void*), void* arg, DWORD* out_code) {
    DWORD slot = ensure_tls_slot();
    if (slot == TLS_OUT_OF_INDEXES) return false;

    ScopedVeh veh_scope;
    SehFrame frame{};
    frame.prev = static_cast<SehFrame*>(TlsGetValue(slot));
    TlsSetValue(slot, &frame);
    int ok = mm_seh_invoke_asm(fn, arg, &frame);
    TlsSetValue(slot, frame.prev);
    if (!ok && out_code) *out_code = frame.code;
    return ok != 0;
}

} // namespace mm::seh
