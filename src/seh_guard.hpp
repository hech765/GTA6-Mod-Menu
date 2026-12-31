#pragma once

#include "common.hpp"
#include <cstdint>

namespace mm::seh {

void install_handler();
void uninstall_handler();

bool guarded_call(void (*fn)(void*), void* arg, DWORD* out_code = nullptr);

template <typename Fn>
inline bool run_guarded(Fn&& fn, DWORD* out_code = nullptr) {
    struct Tr {
        Fn* f;
        static void invoke(void* p) {
            (*static_cast<Tr*>(p)->f)();
        }
    };
    Tr tr{&fn};
    return guarded_call(&Tr::invoke, &tr, out_code);
}

} // namespace mm::seh
