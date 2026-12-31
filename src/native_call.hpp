#pragma once

#include "seh_guard.hpp"

#include <cstdint>
#include <cstring>

namespace mm::nat {

// GTA VI 1.0.2.1 script entity handle (16 bytes = 2 qword slots)
struct alignas(16) ScriptEntity {
    uint64_t a = 0;
    uint64_t b = 0;
    bool valid() const { return a != 0 || b != 0; }
    bool operator==(const ScriptEntity& o) const { return a == o.a && b == o.b; }
    bool operator!=(const ScriptEntity& o) const { return !(*this == o); }
};
static_assert(sizeof(ScriptEntity) == 16);

// GTA VI 1.0.2.1 packs Vector3 as 16 bytes (2 qword slots) loaded via vmovups xmm
struct alignas(16) NatVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};
static_assert(sizeof(NatVec3) == 16);

struct alignas(16) NativeCtx {
    uint64_t* args = nullptr;
    uint64_t* ret = nullptr;
    int32_t   arg_count = 0;
    uint32_t  pad = 0;
};

struct NativeArgs {
    alignas(16) uint64_t buf[24]{};
    int n = 0;

    void push_i32(int32_t v) {
        if (n < 24) {
            buf[n] = 0;
            std::memcpy(&buf[n], &v, sizeof(v));
            ++n;
        }
    }

    void push_u32(uint32_t v) {
        if (n < 24) {
            buf[n] = v;
            ++n;
        }
    }

    void push_bool(bool v) {
        if (n < 24) {
            buf[n] = v ? 1ULL : 0ULL;
            ++n;
        }
    }

    void push_f32(float v) {
        if (n < 24) {
            buf[n] = 0;
            std::memcpy(&buf[n], &v, sizeof(v));
            ++n;
        }
    }

    void push_entity(const ScriptEntity& e) {
        if (n + 2 <= 24) {
            buf[n++] = e.a;
            buf[n++] = e.b;
        }
    }

    void push_vec3(const NatVec3& v) {
        if (n + 2 <= 24) {
            std::memcpy(&buf[n], &v, 16);
            n += 2;
        }
    }
};

using NativeWrapperFn = void(__fastcall*)(NativeCtx*);

inline bool invoke_raw(uintptr_t base, uintptr_t rva, const NativeArgs& a, uint64_t ret_out[4]) {
    if (!base || !rva) return false;
    NativeCtx ctx{};
    ctx.args = const_cast<uint64_t*>(a.buf);
    ctx.ret = ret_out;
    ctx.arg_count = a.n;
    auto fn = reinterpret_cast<NativeWrapperFn>(base + rva);
    return seh::run_guarded([&] { fn(&ctx); });
}

inline bool invoke_void(uintptr_t base, uintptr_t rva, const NativeArgs& a = {}) {
    alignas(16) uint64_t ret[4]{};
    return invoke_raw(base, rva, a, ret);
}

inline int32_t invoke_i32(uintptr_t base, uintptr_t rva, const NativeArgs& a = {}, int32_t fallback = 0) {
    alignas(16) uint64_t ret[4]{};
    if (!invoke_raw(base, rva, a, ret)) return fallback;
    int32_t v = fallback;
    std::memcpy(&v, &ret[0], sizeof(v));
    return v;
}

inline bool invoke_bool(uintptr_t base, uintptr_t rva, const NativeArgs& a = {}, bool fallback = false) {
    alignas(16) uint64_t ret[4]{};
    if (!invoke_raw(base, rva, a, ret)) return fallback;
    return (ret[0] & 0xFFu) != 0;
}

inline float invoke_f32(uintptr_t base, uintptr_t rva, const NativeArgs& a = {}, float fallback = 0.0f) {
    alignas(16) uint64_t ret[4]{};
    if (!invoke_raw(base, rva, a, ret)) return fallback;
    float v = fallback;
    std::memcpy(&v, &ret[0], sizeof(v));
    return v;
}

inline ScriptEntity invoke_entity(uintptr_t base, uintptr_t rva, const NativeArgs& a = {}) {
    alignas(16) uint64_t ret[4]{};
    if (!invoke_raw(base, rva, a, ret)) return {};
    return {ret[0], ret[1]};
}

inline NatVec3 invoke_vec3(uintptr_t base, uintptr_t rva, const NativeArgs& a = {}) {
    alignas(16) uint64_t ret[4]{};
    if (!invoke_raw(base, rva, a, ret)) return {};
    NatVec3 v{};
    std::memcpy(&v, ret, 16);
    return v;
}

inline uint32_t joaat_lower(const char* s) {
    uint32_t h = 0;
    if (!s) return 0;
    while (*s) {
        uint8_t c = static_cast<uint8_t>(*s++);
        if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
        h += c;
        h += (h << 10);
        h ^= (h >> 6);
    }
    h += (h << 3);
    h ^= (h >> 11);
    h += (h << 15);
    return h;
}

} // namespace mm::nat
