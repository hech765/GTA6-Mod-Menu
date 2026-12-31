#pragma once

#include "common.hpp"
#include <cstdint>
#include <string>

namespace mm::wallet {

enum class Bucket : int {
    Wallet = 0,
    Bank   = 1,
    Stash  = 2,
};

enum class Status {
    Ok,
    Unsupported,
    NoPlayer,
    NotReady,
    NoCashItem,
    Invalid,
    AtLimit,
    AccountFull,
    Refused,
    Unconfirmed,
    Faulted,
    Disabled,
};

struct Balances {
    int64_t cash  = 0;
    int64_t bank  = 0;
    int64_t stash = 0;
    int64_t total = 0;
    bool    valid = false;
};

struct ActionReport {
    Status      status = Status::Unsupported;
    int64_t     before = 0;
    int64_t     after  = 0;
    bool        used_direct_bank = false;
    std::string message;
};

constexpr int64_t kWalletCap = 20000LL;
constexpr int64_t kBankCap   = 999999999LL;
constexpr int64_t kStashCap  = 999999999LL;

const char* bucket_name(Bucket b);
const char* status_text(Status s);

// Shared GTA VI 1.0.2.1 runtime helpers (also used by vehicle spawner)
uintptr_t find_game_image(std::string* out_name = nullptr);
uintptr_t bound_image_base();
void ensure_title_tls(uintptr_t image);
bool peek_memory(uintptr_t addr, void* out, size_t len);

bool bind(uintptr_t image_base, std::string* out_error = nullptr);
bool is_bound();
bool has_faulted();

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* out_report = nullptr);

Status read_balances(Balances& out);
ActionReport adjust(Bucket bucket, int64_t delta, const Config& cfg);
ActionReport set_exact(Bucket bucket, int64_t target, const Config& cfg);

// Grants inventory items (e.g., consumables) via GTA VI's native transaction pipeline
// in batches of up to 25 changes. Safe to call on the script thread under SEH.
bool add_items(const uint32_t* item_hashes, const int* quantities, int count, int* out_added = nullptr);

} // namespace mm::wallet
