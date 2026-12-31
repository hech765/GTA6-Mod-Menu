#include "wallet.hpp"
#include "seh_guard.hpp"

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <vector>

namespace mm::wallet {
namespace {

constexpr uint32_t kExpectedTimestamp = 0x6AF783D4u;
constexpr uint32_t kExpectedImageSize = 0x0B06D000u;

constexpr uint32_t kMoneyItemHash     = 0x7C407083u;
constexpr uint32_t kBucketHash[3]     = {
    0x96F2DE61u, // Wallet
    0x545AA73Au, // Bank / BuckMe
    0xA1768710u, // Stash
};

constexpr uint64_t kQtyOff            = 0x18;
constexpr uint64_t kDefOff            = 0x38;
constexpr uint64_t kDefHashOff        = 0x08;
constexpr uint64_t kPedHandleOff      = 0x9C;
constexpr uint64_t kQueryOff          = 0x198;
constexpr uint64_t kTxChangesOff      = 0x16C;
constexpr uint32_t kPayReason         = 0xBC9403C8u;
constexpr uint32_t kSlotSize          = 0x38;

constexpr uintptr_t kRvaTlsInit       = 0x055DB994u;
constexpr uintptr_t kRvaTlsIndex      = 0x06E08B2Cu;

constexpr uintptr_t kInfoRva          = 0x0AB56E38u;
constexpr uintptr_t kNoTransactionRva = 0x0AB3CD80u;
constexpr uintptr_t kNoItemIdRva      = 0x0ABB6900u;

constexpr uintptr_t kEntityFromHandle = 0x050AB0D0u;
constexpr uintptr_t kBankRva          = 0x00B7C910u;
constexpr uintptr_t kStashRva         = 0x00B7C990u;
constexpr uintptr_t kCashRva          = 0x00B7C9E0u;
constexpr uintptr_t kInventoryCashRva = 0x00B7CA10u;
constexpr uintptr_t kTotalRva         = 0x00B7CA30u;
constexpr uintptr_t kHudRva           = 0x00B7CA60u;
constexpr uintptr_t kReadyRva         = 0x00129270u;
constexpr uintptr_t kCurrencyDefRva   = 0x03338D40u;
constexpr uintptr_t kForEachRva       = 0x02EB7360u;
constexpr uintptr_t kItemLookupRva    = 0x02EB6CA0u;
constexpr uintptr_t kCopy16Rva        = 0x008D04C0u;
constexpr uintptr_t kNoopRva          = 0x00004380u;
constexpr uintptr_t kPayRva           = 0x011FC930u;

constexpr uintptr_t kNewTxRva         = 0x02EC2410u;
constexpr uintptr_t kFindSlotsRva     = 0x008F8C70u;
constexpr uintptr_t kMakeChangeRva    = 0x02EBA520u;
constexpr uintptr_t kAddChangeRva     = 0x015A4F20u;
constexpr uintptr_t kFreeChangeRva    = 0x00BFE920u;
constexpr uintptr_t kCommitRva        = 0x00DAABA0u;
constexpr uintptr_t kFreeRva          = 0x04D9C130u;

struct Sig {
    const char* name;
    uint32_t rva;
    uint8_t bytes[12];
};

constexpr Sig kCoreSigs[] = {
    {"kHudRva",           uint32_t(kHudRva),           {0x48, 0x83, 0xEC, 0x48, 0x48, 0x8D, 0x44, 0x24, 0x40, 0x4C, 0x8D, 0x5C}},
    {"kBankRva",          uint32_t(kBankRva),          {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x1D, 0xA5, 0xFD, 0x09, 0x48}},
    {"kStashRva",         uint32_t(kStashRva),         {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x9D, 0xA4, 0xFD, 0x09, 0x48}},
    {"kCashRva",          uint32_t(kCashRva),          {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x4D, 0xA4, 0xFD, 0x09, 0x48}},
    {"kTotalRva",         uint32_t(kTotalRva),         {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0xFD, 0xA3, 0xFD, 0x09, 0x48}},
    {"kReadyRva",         uint32_t(kReadyRva),         {0x48, 0x89, 0xD0, 0x48, 0x85, 0xD2, 0x74, 0x0A, 0x89, 0xCA, 0x48, 0x89}},
    {"kCurrencyDefRva",   uint32_t(kCurrencyDefRva),   {0x56, 0x48, 0x8B, 0x05, 0x58, 0xE8, 0x87, 0x07, 0x48, 0x85, 0xC0, 0x74}},
    {"kForEachRva",       uint32_t(kForEachRva),       {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00}},
    {"kItemLookupRva",    uint32_t(kItemLookupRva),    {0x56, 0x57, 0x66, 0x85, 0xD2, 0x74, 0x6D, 0x0F, 0xB7, 0xD2, 0xC1, 0xE2}},
    {"kCopy16Rva",        uint32_t(kCopy16Rva),        {0x48, 0x85, 0xC9, 0x74, 0x08, 0xC5, 0xF8, 0x10, 0x02, 0xC5, 0xF8, 0x11}},
    {"kNoopRva",          uint32_t(kNoopRva),          {0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
    {"kEntityFromHandle", uint32_t(kEntityFromHandle), {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0}},
};

constexpr Sig kPaySigs[] = {
    {"kInventoryCashRva", uint32_t(kInventoryCashRva), {0x48, 0x85, 0xC9, 0x74, 0x10, 0xBA, 0x83, 0x70, 0x40, 0x7C, 0x41, 0xB8}},
    {"kPayRva",           uint32_t(kPayRva),           {0x4D, 0x85, 0xC9, 0x0F, 0x8F, 0xA7, 0x7E, 0xCC, 0x01, 0x8B, 0x05, 0x41}},
    {"kNewTxRva",         uint32_t(kNewTxRva),         {0x48, 0x83, 0xEC, 0x28, 0x89, 0xD0, 0x48, 0x8D, 0x54, 0x24, 0x27, 0x44}},
    {"kFindSlotsRva",     uint32_t(kFindSlotsRva),     {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81}},
    {"kMakeChangeRva",    uint32_t(kMakeChangeRva),    {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x48}},
    {"kAddChangeRva",     uint32_t(kAddChangeRva),     {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x18, 0x02, 0x00, 0x00}},
    {"kFreeChangeRva",    uint32_t(kFreeChangeRva),    {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48}},
    {"kCommitRva",        uint32_t(kCommitRva),        {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD6, 0x49, 0x8B}},
    {"kFreeRva",          uint32_t(kFreeRva),          {0xE9, 0x1B, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
};

struct alignas(16) Callback {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
};
static_assert(offsetof(Callback, invoke) == 0x50);
static_assert(offsetof(Callback, destroy) == 0x60);

struct alignas(16) SlotList {
    uint32_t capacity;
    uint32_t count;
    uint8_t* data;
    uint8_t  own[4 * kSlotSize];
};
static_assert(offsetof(SlotList, data) == 0x08);
static_assert(offsetof(SlotList, own) == 0x10);

using BalanceFn       = int64_t(__fastcall*)();
using ReadyFn         = uint32_t(__fastcall*)(uint32_t id, uint64_t storage);
using CurrencyDefFn   = void*(__fastcall*)(uint32_t hash);
using ForEachFn       = void(__fastcall*)(uint64_t owner, void* def, void* cb);
using ItemLookupFn    = uint64_t(__fastcall*)(uint64_t items, uint16_t count, uint32_t type, uint32_t variant);
using HudFn           = void(__fastcall*)(int64_t total, int64_t cash, int64_t stash, int64_t bank);
using EntityFn        = uint64_t(__fastcall*)(uint32_t handle);
using PayFn           = void(__fastcall*)(uint64_t query, uint32_t* tx_out, uint32_t item, int64_t amount, uint32_t reason, const uint8_t* flags);
using NewTxFn         = uint64_t(__fastcall*)(uint64_t query, uint32_t reason, uint8_t flags, uint32_t zero);
using FindSlotsFn     = uint8_t(__fastcall*)(uint64_t query, uint32_t item, int64_t amount, SlotList* out, void* def, void* snapshot);
using MakeChangeFn    = void(__fastcall*)(void* change, uint32_t item, int64_t amount, const uint8_t* slot, uint32_t slotId, uint8_t, uint32_t reason, const uint8_t* id, uint64_t, uint8_t);
using AddChangeFn     = void(__fastcall*)(uint64_t tx, void* change, uint8_t flags);
using FreeChangeFn    = void(__fastcall*)(void* change);
using CommitFn        = void(__fastcall*)(uint64_t query, uint32_t* tx_out, uint64_t* tx);
using FreeFn          = void(__fastcall*)(void* p);
using DeleteTxFn      = void(__fastcall*)(uint64_t tx, uint32_t free_it);
using TlsInitFn       = uintptr_t(__fastcall*)();

struct Scan {
    ItemLookupFn lookup;
    uint32_t     count;
    uint64_t     items[8];
};

struct Purse {
    uint64_t inventory = 0;
    uint64_t storage   = 0;
    uint64_t query     = 0;
    uint32_t id        = 0;
};

std::atomic<uintptr_t> g_base{0};
std::atomic<bool> g_bound{false};
std::atomic<bool> g_pay_ok{false};
std::atomic<bool> g_faulted{false};

bool readable(uintptr_t p, size_t n) {
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi{};
    for (uintptr_t q = p & ~uintptr_t(0xFFF); q < p + n; q += 0x1000) {
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(q), &mi, sizeof(mi))) return false;
        if (mi.State != MEM_COMMIT) return false;
        if (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        if (!(mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                            PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
            return false;
        }
    }
    return true;
}

bool writable(uintptr_t p, size_t n) {
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi{};
    for (uintptr_t q = p & ~uintptr_t(0xFFF); q < p + n; q += 0x1000) {
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(q), &mi, sizeof(mi))) return false;
        if (mi.State != MEM_COMMIT) return false;
        if (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        if (!(mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY |
                            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
            return false;
        }
    }
    return true;
}

uint32_t __fastcall collect_item_cb(void* payload, uint64_t element, uint32_t variant) {
    auto* scan = *static_cast<Scan**>(payload);
    const uint64_t list = *reinterpret_cast<const uint64_t*>(element + 0x08);
    const uint16_t count = *reinterpret_cast<const uint16_t*>(element + 0x10);
    const uint64_t item = scan->lookup(list, count, kMoneyItemHash, variant);
    if (item && scan->count < 8) {
        scan->items[scan->count++] = item;
    }
    return 1;
}

bool guarded_balance(uintptr_t base, uintptr_t rva, int64_t& out) {
    DWORD code = 0;
    int64_t val = 0;
    bool ok = seh::run_guarded([&] {
        val = reinterpret_cast<BalanceFn>(base + rva)();
    }, &code);
    if (!ok) {
        Logger::write("wallet: balance getter 0x%llX faulted (0x%08lX)", static_cast<unsigned long long>(rva), code);
        g_faulted.store(true, std::memory_order_release);
        return false;
    }
    out = val;
    return true;
}

bool guarded_hud(uintptr_t base, int64_t total, int64_t cash, int64_t stash, int64_t bank) {
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        reinterpret_cast<HudFn>(base + kHudRva)(total, cash, stash, bank);
    }, &code);
    if (!ok) {
        Logger::write("wallet: HUD notify faulted (0x%08lX)", code);
    }
    return ok;
}

bool guarded_local_ped(uintptr_t base, uint64_t& ped_out) {
    ped_out = 0;
    DWORD code = 0;
    uint64_t ped = 0;
    bool ok = seh::run_guarded([&] {
        const uint64_t info = *reinterpret_cast<const uint64_t*>(base + kInfoRva);
        if (!info) return;
        const uint32_t handle = *reinterpret_cast<const uint32_t*>(info + kPedHandleOff);
        if (!handle) return;
        ped = reinterpret_cast<EntityFn>(base + kEntityFromHandle)(handle);
    }, &code);
    if (!ok) {
        Logger::write("wallet: local ped lookup faulted (0x%08lX)", code);
        return false;
    }
    ped_out = ped;
    return ped != 0;
}

int guarded_collect(uintptr_t base, uint64_t ped, uint32_t bucket_hash, Scan& scan) {
    int rc = 3;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        const uint32_t id = *reinterpret_cast<const uint32_t*>(ped + 0x0C);
        const uint64_t storage = *reinterpret_cast<const uint64_t*>(ped + 0x10);
        if (!reinterpret_cast<ReadyFn>(base + kReadyRva)(id, storage)) {
            rc = 1;
            return;
        }
        void* def = reinterpret_cast<CurrencyDefFn>(base + kCurrencyDefRva)(bucket_hash);
        if (!def) {
            rc = 2;
            return;
        }
        Callback cb{};
        cb.payload[0] = &scan;
        cb.invoke = reinterpret_cast<void*>(&collect_item_cb);
        cb.copy = reinterpret_cast<void*>(base + kCopy16Rva);
        cb.destroy = reinterpret_cast<void*>(base + kNoopRva);
        reinterpret_cast<ForEachFn>(base + kForEachRva)(ped, def, &cb);
        rc = 0;
    }, &code);
    if (!ok) {
        Logger::write("wallet: inventory walk faulted (0x%08lX)", code);
        g_faulted.store(true, std::memory_order_release);
        return 3;
    }
    return rc;
}

bool guarded_write64(uint64_t addr, int64_t val) {
    if (!writable(addr, 8)) return false;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        *reinterpret_cast<volatile int64_t*>(addr) = val;
    }, &code);
    if (!ok) {
        Logger::write("wallet: write64 at 0x%llX faulted (0x%08lX)", static_cast<unsigned long long>(addr), code);
        g_faulted.store(true, std::memory_order_release);
    }
    return ok;
}

bool get_local_purse(uintptr_t base, Purse& out) {
    out = {};
    uint64_t ped = 0;
    if (!guarded_local_ped(base, ped) || !ped) return false;
    out.inventory = ped;
    if (!peek_memory(ped + 0x0C, &out.id, 4) ||
        !peek_memory(ped + 0x10, &out.storage, 8) ||
        !peek_memory(ped + kQueryOff, &out.query, 8) ||
        !readable(out.query, 8)) {
        out = {};
        return false;
    }
    return true;
}

int guarded_wallet_pay(uintptr_t base, const Purse& p, int64_t amount) {
    int rc = 3;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        if (!reinterpret_cast<ReadyFn>(base + kReadyRva)(p.id, p.storage)) {
            rc = 1;
            return;
        }
        const uint32_t none = *reinterpret_cast<const uint32_t*>(base + kNoTransactionRva);
        uint32_t tx = none;
        const uint8_t flags = 0;
        reinterpret_cast<PayFn>(base + kPayRva)(p.query, &tx, kMoneyItemHash, amount, kPayReason, &flags);
        rc = (tx != none) ? 0 : 2;
    }, &code);
    if (!ok) {
        Logger::write("wallet: wallet pay faulted (0x%08lX)", code);
        g_faulted.store(true, std::memory_order_release);
        return 3;
    }
    return rc;
}

int guarded_bank_pay(uintptr_t base, const Purse& p, int64_t amount, int64_t& fits_out) {
    fits_out = 0;
    int rc = 3;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        if (!reinterpret_cast<ReadyFn>(base + kReadyRva)(p.id, p.storage)) {
            rc = 1;
            return;
        }
        void* def = reinterpret_cast<CurrencyDefFn>(base + kCurrencyDefRva)(kBucketHash[static_cast<int>(Bucket::Bank)]);
        if (!def) {
            rc = 2;
            return;
        }
        const uint32_t none = *reinterpret_cast<const uint32_t*>(base + kNoTransactionRva);
        uint32_t transaction = none;
        uint64_t tx = reinterpret_cast<NewTxFn>(base + kNewTxRva)(p.query, kPayReason, 0, 0);
        if (!tx) {
            rc = 2;
            return;
        }
        SlotList slots{};
        slots.capacity = 4;
        slots.count = 0;
        slots.data = slots.own;
        const bool found = reinterpret_cast<FindSlotsFn>(base + kFindSlotsRva)(p.query, kMoneyItemHash, amount, &slots, def, nullptr) != 0;
        for (uint32_t k = 0; found && slots.data && k < slots.count && k < 64; ++k) {
            const uint8_t* slot = slots.data + k * kSlotSize;
            const uint32_t slot_id = *reinterpret_cast<const uint32_t*>(slot + 0x30);
            const int64_t part = *reinterpret_cast<const int64_t*>(slot + 0x20);
            if (!slot_id ||
                !*reinterpret_cast<const uint64_t*>(slot) ||
                !*reinterpret_cast<const uint64_t*>(slot + 8) ||
                part <= 0) {
                continue;
            }
            alignas(16) uint8_t change[0x200] = {};
            alignas(16) uint8_t id[16];
            std::memcpy(id, reinterpret_cast<const void*>(base + kNoItemIdRva), 16);
            reinterpret_cast<MakeChangeFn>(base + kMakeChangeRva)(change, kMoneyItemHash, part, slot, slot_id, 0, kPayReason, id, 0, 1);
            reinterpret_cast<AddChangeFn>(base + kAddChangeRva)(tx, change, 0);
            reinterpret_cast<FreeChangeFn>(base + kFreeChangeRva)(change);
            fits_out += part;
        }
        if (*reinterpret_cast<const uint32_t*>(tx + kTxChangesOff)) {
            reinterpret_cast<CommitFn>(base + kCommitRva)(p.query, &transaction, &tx);
        } else {
            (*reinterpret_cast<DeleteTxFn**>(tx))[3](tx, 1);
        }
        if (slots.data && slots.data != slots.own) {
            reinterpret_cast<FreeFn>(base + kFreeRva)(slots.data);
        }
        if (transaction != none) {
            rc = 0;
        } else {
            rc = (found && slots.count && fits_out == 0) ? 4 : 2;
        }
    }, &code);
    if (!ok) {
        Logger::write("wallet: bank deposit faulted (0x%08lX)", code);
        g_faulted.store(true, std::memory_order_release);
        return 3;
    }
    return rc;
}

ActionReport credit_wallet_tx(uintptr_t base, int64_t amount, int64_t cap) {
    ActionReport rep{};
    if (!g_pay_ok.load(std::memory_order_acquire)) {
        rep.status = Status::Unsupported;
        rep.message = "Wallet payment pipeline unavailable";
        return rep;
    }
    Purse p{};
    if (!get_local_purse(base, p)) {
        rep.status = Status::NoPlayer;
        rep.message = "No active player character";
        return rep;
    }
    int64_t before = 0;
    if (!guarded_balance(base, kCashRva, before)) {
        rep.status = Status::Faulted; rep.message = "Balance read faulted"; return rep;
    }
    rep.before = before; rep.after = before;
    if (before >= cap) {
        rep.status = Status::AtLimit;
        rep.message = "Wallet already at limit (" + format_money(cap) + ")";
        return rep;
    }
    int64_t pay = std::min(amount, cap - before);
    int rc = guarded_wallet_pay(base, p, pay);
    Logger::write("wallet: pay_tx %lld (before=%lld, cap=%lld, rc=%d)",
                  static_cast<long long>(pay), static_cast<long long>(before), static_cast<long long>(cap), rc);
    if (rc == 3) { rep.status = Status::Faulted; rep.message = "Payment call faulted"; return rep; }
    if (rc == 1) { rep.status = Status::NotReady; rep.message = "Inventory not ready"; return rep; }
    if (rc == 2) { rep.status = Status::Refused; rep.message = "Game refused wallet payment"; return rep; }

    for (int i = 0; i < 25; ++i) {
        Sleep(100);
        int64_t now = 0;
        if (!guarded_balance(base, kCashRva, now)) {
            rep.status = Status::Faulted; rep.message = "Balance poll faulted"; return rep;
        }
        if (now > before) {
            rep.status = Status::Ok; rep.after = now;
            Balances b{};
            if (read_balances(b) == Status::Ok) {
                guarded_hud(base, b.total, b.cash, b.stash, b.bank);
            }
            rep.message = "Wallet: " + format_money(before) + " -> " + format_money(now);
            Logger::write("wallet: pay_tx confirmed %lld -> %lld after %d ms",
                          static_cast<long long>(before), static_cast<long long>(now), (i + 1) * 100);
            return rep;
        }
    }
    rep.status = Status::Unconfirmed;
    rep.message = "Payment submitted; balance did not change in time";
    return rep;
}

ActionReport deposit_bank_tx(uintptr_t base, int64_t amount) {
    ActionReport rep{};
    if (!g_pay_ok.load(std::memory_order_acquire)) {
        rep.status = Status::Unsupported;
        rep.message = "Bank transaction pipeline unavailable";
        return rep;
    }
    Purse p{};
    if (!get_local_purse(base, p)) {
        rep.status = Status::NoPlayer; rep.message = "No active player character"; return rep;
    }
    int64_t before = 0;
    if (!guarded_balance(base, kBankRva, before)) {
        rep.status = Status::Faulted; rep.message = "Bank balance read faulted"; return rep;
    }
    rep.before = before; rep.after = before;
    if (before >= kBankCap) {
        rep.status = Status::AtLimit;
        rep.message = "Bank already at max (" + format_money(kBankCap) + ")";
        return rep;
    }
    int64_t pay = std::min(amount, kBankCap - before);
    int64_t fits = 0;
    int rc = guarded_bank_pay(base, p, pay, fits);
    Logger::write("wallet: BuckMe deposit %lld (before=%lld, fits=%lld, rc=%d)",
                  static_cast<long long>(pay), static_cast<long long>(before), static_cast<long long>(fits), rc);
    if (rc == 3) { rep.status = Status::Faulted; rep.message = "Bank deposit faulted"; return rep; }
    if (rc == 1) { rep.status = Status::NotReady; rep.message = "Inventory not ready"; return rep; }
    if (rc == 4) { rep.status = Status::AccountFull; rep.message = "BuckMe account full for current story cap"; return rep; }
    if (rc == 2) { rep.status = Status::Refused; rep.message = "Bank deposit refused by game"; return rep; }

    for (int i = 0; i < 30; ++i) {
        Sleep(100);
        int64_t now = 0;
        if (!guarded_balance(base, kBankRva, now)) {
            rep.status = Status::Faulted; rep.message = "Bank poll faulted"; return rep;
        }
        if (now > before) {
            rep.status = Status::Ok; rep.after = now;
            rep.message = "Bank: " + format_money(before) + " -> " + format_money(now) + " (deposited)";
            return rep;
        }
    }
    rep.status = Status::Unconfirmed;
    rep.message = "Bank deposit sent; awaiting game sync";
    return rep;
}

ActionReport direct_edit_bucket(uintptr_t base, Bucket bucket, int64_t target, int64_t cap) {
    ActionReport rep{};
    if (target < 1) target = 1;
    if (target > cap) target = cap;

    uint64_t ped = 0;
    if (!guarded_local_ped(base, ped) || !ped) {
        rep.status = Status::NoPlayer; rep.message = "No active player character"; return rep;
    }

    Scan scan{};
    scan.lookup = reinterpret_cast<ItemLookupFn>(base + kItemLookupRva);
    int walked = guarded_collect(base, ped, kBucketHash[static_cast<int>(bucket)], scan);
    if (walked == 3) { rep.status = Status::Faulted; rep.message = "Inventory walk faulted"; return rep; }
    if (walked != 0) {
        Logger::write("wallet: direct_edit %s walked=%d (not ready)", bucket_name(bucket), walked);
        rep.status = Status::NotReady; rep.message = "Inventory not ready"; return rep;
    }
    if (scan.count == 0) {
        Logger::write("wallet: direct_edit %s found 0 cash stacks", bucket_name(bucket));
        rep.status = Status::NoCashItem;
        rep.message = std::string(bucket_name(bucket)) + " has no cash item yet ($0)";
        return rep;
    }

    int64_t q[8] = {};
    for (uint32_t k = 0; k < scan.count; ++k) {
        uint64_t def = 0;
        uint32_t type = 0;
        if (!peek_memory(scan.items[k] + kDefOff, &def, 8) || !def ||
            !peek_memory(def + kDefHashOff, &type, 4) || type != kMoneyItemHash ||
            !peek_memory(scan.items[k] + kQtyOff, &q[k], 8) || q[k] < 0 || q[k] > 1000000000000LL) {
            rep.status = Status::Invalid; rep.message = "Cash item integrity check failed"; return rep;
        }
    }

    int64_t now = q[0];
    if (bucket == Bucket::Wallet && !guarded_balance(base, kCashRva, now)) { rep.status = Status::Faulted; rep.message = "Cash read faulted"; return rep; }
    if (bucket == Bucket::Bank && !guarded_balance(base, kBankRva, now))   { rep.status = Status::Faulted; rep.message = "Bank read faulted"; return rep; }
    if (bucket == Bucket::Stash && !guarded_balance(base, kStashRva, now)) { rep.status = Status::Faulted; rep.message = "Stash read faulted"; return rep; }
    rep.before = now; rep.after = now;

    int64_t nq[8] = {};
    for (uint32_t k = 0; k < scan.count; ++k) nq[k] = q[k];
    int64_t delta = target - now;
    if (delta >= 0 || bucket == Bucket::Wallet) {
        nq[0] = q[0] + delta;
        if (nq[0] < 1) nq[0] = 1;
    } else {
        int64_t cut = -delta;
        for (int k = static_cast<int>(scan.count) - 1; k >= 0 && cut > 0; --k) {
            int64_t take = std::min(nq[k] - 1, cut);
            if (take > 0) { nq[k] -= take; cut -= take; }
        }
    }

    for (uint32_t k = 0; k < scan.count; ++k) {
        if (nq[k] == q[k]) continue;
        if (!guarded_write64(scan.items[k] + kQtyOff, nq[k])) {
            rep.status = Status::Faulted; rep.message = "Cash write faulted"; return rep;
        }
    }

    Balances b{};
    if (read_balances(b) == Status::Ok) {
        if (bucket == Bucket::Wallet) {
            rep.after = b.cash;
            guarded_hud(base, b.total, b.cash, b.stash, b.bank);
        } else if (bucket == Bucket::Bank) {
            rep.after = b.bank;
            rep.used_direct_bank = true;
        } else {
            rep.after = b.stash;
        }
    } else {
        rep.after = nq[0];
    }

    rep.status = Status::Ok;
    if (bucket == Bucket::Bank) {
        rep.message = "Bank: " + format_money(rep.before) + " -> " + format_money(rep.after) + " (save/reload to sync)";
    } else {
        rep.message = std::string(bucket_name(bucket)) + ": " + format_money(rep.before) + " -> " + format_money(rep.after);
    }
    return rep;
}

} // namespace

const char* bucket_name(Bucket b) {
    switch (b) {
        case Bucket::Wallet: return "Wallet";
        case Bucket::Bank:   return "Bank (BuckMe)";
        case Bucket::Stash:  return "Stash";
    }
    return "Wallet";
}

const char* status_text(Status s) {
    switch (s) {
        case Status::Ok:          return "OK";
        case Status::Unsupported: return "Unsupported game build";
        case Status::NoPlayer:    return "No active player character";
        case Status::NotReady:    return "Inventory not ready yet";
        case Status::NoCashItem:  return "Container has no cash item ($0)";
        case Status::Invalid:     return "Invalid amount";
        case Status::AtLimit:     return "Already at maximum limit";
        case Status::AccountFull: return "BuckMe account full for story cap";
        case Status::Refused:     return "Transaction refused by game";
        case Status::Unconfirmed: return "Transaction sent; awaiting sync";
        case Status::Faulted:     return "Faulted; cash editing disabled";
        case Status::Disabled:    return "Disabled in gta6_mod_menu.ini";
    }
    return "Unknown";
}

bool peek_memory(uintptr_t addr, void* out, size_t len) {
    if (!readable(addr, len)) return false;
    return seh::run_guarded([&] {
        std::memcpy(out, reinterpret_cast<const void*>(addr), len);
    });
}

void ensure_title_tls(uintptr_t image) {
    thread_local bool tls_ready = false;
    if (tls_ready || !image) return;
    DWORD code = 0;
    bool ok = seh::run_guarded([&] {
        uintptr_t tls_array = 0;
        asm volatile("movq %%gs:0x58, %0" : "=r"(tls_array));
        uint32_t idx = *reinterpret_cast<const uint32_t*>(image + kRvaTlsIndex);
        uintptr_t block = *reinterpret_cast<const uintptr_t*>(tls_array + 8ULL * idx);
        if (!block || *reinterpret_cast<const uint8_t*>(block + 8) == 0) {
            reinterpret_cast<TlsInitFn>(image + kRvaTlsInit)();
        }
    }, &code);
    if (ok) {
        tls_ready = true;
    } else {
        Logger::write("runtime: ensure_title_tls faulted (0x%08lX)", code);
    }
}

uintptr_t bound_image_base() {
    return g_base.load(std::memory_order_acquire);
}

uintptr_t find_game_image(std::string* out_name) {
    HMODULE mods[1024]{};
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return 0;
    size_t count = std::min<size_t>(needed / sizeof(HMODULE), std::size(mods));
    for (size_t i = 0; i < count; ++i) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mods[i]);
        uint16_t mz = 0;
        uint32_t pe_off = 0, sig = 0, ts = 0, img_size = 0;
        if (!peek_memory(base, &mz, 2) || mz != 0x5A4D) continue;
        if (!peek_memory(base + 0x3C, &pe_off, 4) || pe_off < 0x40 || pe_off > 0x1000) continue;
        if (!peek_memory(base + pe_off, &sig, 4) || sig != 0x00004550u) continue;
        if (!peek_memory(base + pe_off + 8, &ts, 4)) continue;
        if (!peek_memory(base + pe_off + 0x18 + 0x38, &img_size, 4)) continue;
        if (ts == kExpectedTimestamp && img_size == kExpectedImageSize) {
            if (out_name) {
                char name_buf[MAX_PATH]{};
                if (GetModuleBaseNameA(GetCurrentProcess(), mods[i], name_buf, MAX_PATH)) {
                    *out_name = name_buf;
                }
            }
            return base;
        }
    }
    return 0;
}

bool bind(uintptr_t image_base, std::string* out_error) {
    if (!image_base) {
        if (out_error) *out_error = "Game image base is null";
        return false;
    }
    for (const Sig& s : kCoreSigs) {
        uint8_t got[12]{};
        if (!peek_memory(image_base + s.rva, got, 12) || std::memcmp(got, s.bytes, 12) != 0) {
            if (out_error) *out_error = std::string("Signature mismatch at ") + s.name;
            Logger::write("wallet: core signature mismatch at %s (RVA 0x%08X)", s.name, s.rva);
            return false;
        }
    }
    bool pay_ok = true;
    for (const Sig& s : kPaySigs) {
        uint8_t got[12]{};
        if (!peek_memory(image_base + s.rva, got, 12) || std::memcmp(got, s.bytes, 12) != 0) {
            Logger::write("wallet: pay signature mismatch at %s (RVA 0x%08X)", s.name, s.rva);
            pay_ok = false;
            break;
        }
    }
    g_base.store(image_base, std::memory_order_release);
    g_pay_ok.store(pay_ok, std::memory_order_release);
    g_bound.store(true, std::memory_order_release);
    Logger::write("wallet: bound to 0x%llX (pay_pipeline=%s)",
                  static_cast<unsigned long long>(image_base), pay_ok ? "ok" : "off");
    return true;
}

bool is_bound() { return g_bound.load(std::memory_order_acquire); }
bool has_faulted() { return g_faulted.load(std::memory_order_acquire); }

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* out_report) {
    std::ifstream f(exe_path, std::ios::binary);
    if (!f) { if (out_report) *out_report = "Cannot open file"; return false; }
    auto read_at = [&](uint64_t off, void* dst, size_t n) -> bool {
        f.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        return static_cast<bool>(f.read(static_cast<char*>(dst), static_cast<std::streamsize>(n)));
    };
    uint16_t mz = 0, num_sec = 0, opt_size = 0;
    uint32_t pe_off = 0, pe_sig = 0, ts = 0, img_size = 0;
    if (!read_at(0, &mz, 2) || mz != 0x5A4D) return false;
    if (!read_at(0x3C, &pe_off, 4)) return false;
    if (!read_at(pe_off, &pe_sig, 4) || pe_sig != 0x00004550u) return false;
    if (!read_at(pe_off + 6, &num_sec, 2)) return false;
    if (!read_at(pe_off + 8, &ts, 4)) return false;
    if (!read_at(pe_off + 20, &opt_size, 2)) return false;
    if (!read_at(pe_off + 24 + 0x38, &img_size, 4)) return false;
    if (ts != kExpectedTimestamp || img_size != kExpectedImageSize) return false;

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

    bool ok = check_list(kCoreSigs, std::size(kCoreSigs)) && check_list(kPaySigs, std::size(kPaySigs));
    if (ok && out_report) {
        *out_report = "Wallet: " + std::to_string(matched) + "/" + std::to_string(total) + " signatures";
    }
    return ok;
}

Status read_balances(Balances& out) {
    out = {};
    if (g_faulted.load(std::memory_order_acquire)) return Status::Faulted;
    if (!g_bound.load(std::memory_order_acquire)) return Status::Unsupported;
    uintptr_t base = g_base.load(std::memory_order_acquire);
    ensure_title_tls(base);

    uint64_t ped = 0;
    if (!guarded_local_ped(base, ped) || !ped) return Status::NoPlayer;

    if (!guarded_balance(base, kCashRva, out.cash)) return Status::Faulted;
    if (!guarded_balance(base, kBankRva, out.bank)) return Status::Faulted;
    if (!guarded_balance(base, kStashRva, out.stash)) return Status::Faulted;
    if (!guarded_balance(base, kTotalRva, out.total)) return Status::Faulted;
    out.valid = true;
    return Status::Ok;
}

ActionReport adjust(Bucket bucket, int64_t delta, const Config& cfg) {
    ActionReport rep{};
    if (g_faulted.load(std::memory_order_acquire)) { rep.status = Status::Faulted; rep.message = status_text(rep.status); return rep; }
    if (!g_bound.load(std::memory_order_acquire))   { rep.status = Status::Unsupported; rep.message = status_text(rep.status); return rep; }
    if (delta == 0) { rep.status = Status::Invalid; rep.message = "Amount must be non-zero"; return rep; }
    uintptr_t base = g_base.load(std::memory_order_acquire);
    ensure_title_tls(base);

    Balances b{};
    Status rs = read_balances(b);
    if (rs != Status::Ok) { rep.status = rs; rep.message = status_text(rs); return rep; }

    if (bucket == Bucket::Wallet) {
        int64_t cap = cfg.allow_over_wallet_cap ? kBankCap : kWalletCap;
        if (delta > 0) {
            if (b.cash >= cap) {
                rep.status = Status::AtLimit; rep.before = b.cash; rep.after = b.cash;
                rep.message = "Wallet at cap (" + format_money(cap) + ") — use Bank for more";
                return rep;
            }
            // Prefer the game's real wallet payment transaction (works from $0 and any balance up to $20,000)
            if (b.cash < kWalletCap) {
                int64_t tx_cap = std::min(cap, kWalletCap);
                ActionReport tx_rep = credit_wallet_tx(base, delta, tx_cap);
                if (tx_rep.status == Status::Ok) return tx_rep;
                if (b.cash == 0) return tx_rep;
            }
            int64_t target = std::clamp<int64_t>(b.cash + delta, 1, cap);
            return direct_edit_bucket(base, Bucket::Wallet, target, cap);
        }
        int64_t target = std::clamp<int64_t>(b.cash + delta, 1, cap);
        return direct_edit_bucket(base, Bucket::Wallet, target, cap);
    }

    if (bucket == Bucket::Bank) {
        if (delta > 0) return deposit_bank_tx(base, delta);
        if (!cfg.allow_direct_bank_lower) {
            rep.status = Status::Disabled; rep.message = "Bank lowering disabled in gta6_mod_menu.ini"; return rep;
        }
        int64_t target = std::clamp<int64_t>(b.bank + delta, 1, kBankCap);
        return direct_edit_bucket(base, Bucket::Bank, target, kBankCap);
    }

    int64_t target = std::clamp<int64_t>(b.stash + delta, 1, kStashCap);
    return direct_edit_bucket(base, Bucket::Stash, target, kStashCap);
}

ActionReport set_exact(Bucket bucket, int64_t target, const Config& cfg) {
    ActionReport rep{};
    if (g_faulted.load(std::memory_order_acquire)) { rep.status = Status::Faulted; rep.message = status_text(rep.status); return rep; }
    if (!g_bound.load(std::memory_order_acquire))   { rep.status = Status::Unsupported; rep.message = status_text(rep.status); return rep; }
    if (target < 1) { rep.status = Status::Invalid; rep.message = "Minimum amount is $1"; return rep; }
    uintptr_t base = g_base.load(std::memory_order_acquire);
    ensure_title_tls(base);

    Balances b{};
    Status rs = read_balances(b);
    if (rs != Status::Ok) { rep.status = rs; rep.message = status_text(rs); return rep; }

    if (bucket == Bucket::Wallet) {
        int64_t cap = cfg.allow_over_wallet_cap ? kBankCap : kWalletCap;
        target = std::min(target, cap);
        if (target == b.cash) {
            rep.status = Status::Ok; rep.before = b.cash; rep.after = b.cash;
            rep.message = "Wallet already at " + format_money(b.cash);
            return rep;
        }
        if (target > b.cash && b.cash < kWalletCap) {
            int64_t tx_target = std::min(target, kWalletCap);
            ActionReport tx_rep = credit_wallet_tx(base, tx_target - b.cash, tx_target);
            if (tx_rep.status == Status::Ok) {
                if (target <= kWalletCap) return tx_rep;
                // User explicitly opted into >$20k wallet cap: finish with direct edit
                return direct_edit_bucket(base, Bucket::Wallet, target, cap);
            }
            if (b.cash == 0) return tx_rep;
        }
        return direct_edit_bucket(base, Bucket::Wallet, target, cap);
    }

    if (bucket == Bucket::Bank) {
        target = std::min(target, kBankCap);
        if (target == b.bank) {
            rep.status = Status::Ok; rep.before = b.bank; rep.after = b.bank;
            rep.message = "Bank already at " + format_money(b.bank);
            return rep;
        }
        if (target > b.bank) return deposit_bank_tx(base, target - b.bank);
        if (!cfg.allow_direct_bank_lower) {
            rep.status = Status::Disabled; rep.message = "Bank lowering disabled in gta6_mod_menu.ini"; return rep;
        }
        return direct_edit_bucket(base, Bucket::Bank, target, kBankCap);
    }

    target = std::min(target, kStashCap);
    return direct_edit_bucket(base, Bucket::Stash, target, kStashCap);
}

bool add_items(const uint32_t* item_hashes, const int* quantities, int count, int* out_added) {
    if (out_added) *out_added = 0;
    if (!item_hashes || !quantities || count <= 0) return false;
    if (g_faulted.load(std::memory_order_acquire)) return false;
    if (!g_bound.load(std::memory_order_acquire) || !g_pay_ok.load(std::memory_order_acquire)) return false;

    uintptr_t base = g_base.load(std::memory_order_acquire);
    ensure_title_tls(base);

    Purse p{};
    if (!get_local_purse(base, p)) return false;

    int total_added = 0;
    bool committed_any = false;
    constexpr int kBatchCap = 25;

    for (int offset = 0; offset < count; offset += kBatchCap) {
        int batch_n = std::min(kBatchCap, count - offset);
        int rc = 3;
        int batch_added = 0;
        DWORD code = 0;
        bool ok = seh::run_guarded([&] {
            if (!reinterpret_cast<ReadyFn>(base + kReadyRva)(p.id, p.storage)) {
                rc = 1;
                return;
            }
            const uint32_t none = *reinterpret_cast<const uint32_t*>(base + kNoTransactionRva);
            uint32_t transaction = none;
            uint64_t tx = reinterpret_cast<NewTxFn>(base + kNewTxRva)(p.query, kPayReason, 0, 0);
            if (!tx) { rc = 2; return; }

            for (int i = 0; i < batch_n; ++i) {
                uint32_t item = item_hashes[offset + i];
                int64_t qty = quantities[offset + i];
                if (!item || qty <= 0) continue;

                SlotList slots{};
                slots.capacity = 4;
                slots.count = 0;
                slots.data = slots.own;
                // Passing def=nullptr makes FindSlots auto-resolve the item's own definition (verified at 0x1408F8CA0)
                const bool found = reinterpret_cast<FindSlotsFn>(base + kFindSlotsRva)(p.query, item, qty, &slots, nullptr, nullptr) != 0;
                for (uint32_t k = 0; found && slots.data && k < slots.count && k < 64; ++k) {
                    const uint8_t* slot = slots.data + k * kSlotSize;
                    const uint32_t slot_id = *reinterpret_cast<const uint32_t*>(slot + 0x30);
                    const int64_t part = *reinterpret_cast<const int64_t*>(slot + 0x20);
                    if (!slot_id ||
                        !*reinterpret_cast<const uint64_t*>(slot) ||
                        !*reinterpret_cast<const uint64_t*>(slot + 8) ||
                        part <= 0) {
                        continue;
                    }
                    alignas(16) uint8_t change[0x200] = {};
                    alignas(16) uint8_t id[16];
                    std::memcpy(id, reinterpret_cast<const void*>(base + kNoItemIdRva), 16);
                    reinterpret_cast<MakeChangeFn>(base + kMakeChangeRva)(change, item, part, slot, slot_id, 0, kPayReason, id, 0, 1);
                    reinterpret_cast<AddChangeFn>(base + kAddChangeRva)(tx, change, 0);
                    reinterpret_cast<FreeChangeFn>(base + kFreeChangeRva)(change);
                    batch_added += static_cast<int>(part);
                }
                if (slots.data && slots.data != slots.own) {
                    reinterpret_cast<FreeFn>(base + kFreeRva)(slots.data);
                }
            }

            if (*reinterpret_cast<const uint32_t*>(tx + kTxChangesOff)) {
                reinterpret_cast<CommitFn>(base + kCommitRva)(p.query, &transaction, &tx);
                rc = (transaction != none) ? 0 : 2;
            } else {
                (*reinterpret_cast<DeleteTxFn**>(tx))[3](tx, 1);
                rc = 2;
            }
        }, &code);

        if (!ok) {
            Logger::write("wallet: add_items faulted (0x%08lX)", code);
            break;
        }
        if (rc == 0) {
            committed_any = true;
            total_added += batch_added;
        } else {
            break;
        }
    }

    if (out_added) *out_added = total_added;
    Logger::write("wallet: add_items count=%d -> added=%d ok=%d", count, total_added, int(committed_any));
    return committed_any;
}

} // namespace mm::wallet
