#pragma once

// Minimal, self-contained Win64 x86_64 E8 rel32 call-site hook patcher for GTA VI 1.0.2.1.
// Redirects specific `CALL rel32` call sites through a +/-2 GiB relay stub so we never
// collide with prologue hooks installed by VISE (e.g. vise.anim.pose on 0x04DA5740) or
// other plugins. Restores all original rel32 bytes cleanly on shutdown.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace payne::hooks {

struct PatchedSite {
    uintptr_t call_addr = 0;
    int32_t orig_rel32 = 0;
};

class CallSitePatcher {
public:
    CallSitePatcher() = default;
    ~CallSitePatcher() { uninstall_all(); }

    CallSitePatcher(const CallSitePatcher&) = delete;
    CallSitePatcher& operator=(const CallSitePatcher&) = delete;

    // Allocates an executable relay page within +/-1.8 GiB of `game_base`.
    bool init(uintptr_t game_base, size_t game_size) {
        if (relay_base_) return true;
        if (game_base == 0 || game_size == 0) return false;
        game_base_ = game_base;
        game_size_ = game_size;

        const uintptr_t img_end = (game_base + game_size + 0xFFFFULL) & ~0xFFFFULL;
        for (int64_t step = 0; step < 4096; ++step) {
            const uintptr_t cand_hi = img_end + static_cast<uintptr_t>(step) * 0x10000ULL;
            if (cand_hi - game_base < 0x70000000ULL) {
                void* p = VirtualAlloc(reinterpret_cast<void*>(cand_hi), 0x1000,
                                       MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                if (p) {
                    relay_base_ = reinterpret_cast<uint8_t*>(p);
                    relay_used_ = 0;
                    return true;
                }
            }
            if (game_base > static_cast<uintptr_t>(step + 2) * 0x10000ULL) {
                const uintptr_t cand_lo =
                    ((game_base & ~0xFFFFULL) - static_cast<uintptr_t>(step + 1) * 0x10000ULL);
                if (cand_lo >= 0x10000ULL && (game_base + game_size) - cand_lo < 0x70000000ULL) {
                    void* p = VirtualAlloc(reinterpret_cast<void*>(cand_lo), 0x1000,
                                           MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                    if (p) {
                        relay_base_ = reinterpret_cast<uint8_t*>(p);
                        relay_used_ = 0;
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // Redirects `CALL <expected_target_rva>` at `call_rva` to `detour`.
    bool redirect_call(uint32_t call_rva, uint32_t expected_target_rva, void* detour) {
        if (!relay_base_ || !detour) return false;
        if (static_cast<size_t>(call_rva) + 5 > game_size_) return false;
        if (relay_used_ + 16 > 0x1000) return false;

        const uintptr_t call_addr = game_base_ + call_rva;
        const uintptr_t expected_target = game_base_ + expected_target_rva;
        const uint8_t* site = reinterpret_cast<const uint8_t*>(call_addr);

        if (site[0] != 0xE8) return false;
        int32_t orig_rel = 0;
        std::memcpy(&orig_rel, site + 1, sizeof(orig_rel));
        const uintptr_t decoded_target =
            static_cast<uintptr_t>(static_cast<int64_t>(call_addr + 5) + static_cast<int64_t>(orig_rel));
        if (decoded_target != expected_target) return false;

        uint8_t* stub = relay_base_ + relay_used_;
        const uintptr_t stub_addr = reinterpret_cast<uintptr_t>(stub);
        const int64_t new_rel64 =
            static_cast<int64_t>(stub_addr) - static_cast<int64_t>(call_addr + 5);
        if (new_rel64 < INT32_MIN || new_rel64 > INT32_MAX) return false;

        stub[0] = 0x48;
        stub[1] = 0xB8;
        const uint64_t dst64 = reinterpret_cast<uint64_t>(detour);
        std::memcpy(stub + 2, &dst64, sizeof(dst64));
        stub[10] = 0xFF;
        stub[11] = 0xE0;
        stub[12] = 0xCC;
        stub[13] = 0xCC;
        stub[14] = 0xCC;
        stub[15] = 0xCC;
        relay_used_ += 16;

        DWORD old_prot = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(call_addr), 5, PAGE_EXECUTE_READWRITE, &old_prot)) {
            return false;
        }
        const int32_t new_rel = static_cast<int32_t>(new_rel64);
        std::memcpy(reinterpret_cast<void*>(call_addr + 1), &new_rel, sizeof(new_rel));
        DWORD dummy = 0;
        VirtualProtect(reinterpret_cast<void*>(call_addr), 5, old_prot, &dummy);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(call_addr), 5);
        FlushInstructionCache(GetCurrentProcess(), stub, 16);

        patched_.push_back(PatchedSite{call_addr, orig_rel});
        return true;
    }

    void uninstall_all() {
        for (auto it = patched_.rbegin(); it != patched_.rend(); ++it) {
            DWORD old_prot = 0;
            if (VirtualProtect(reinterpret_cast<void*>(it->call_addr), 5,
                               PAGE_EXECUTE_READWRITE, &old_prot)) {
                std::memcpy(reinterpret_cast<void*>(it->call_addr + 1), &it->orig_rel32,
                            sizeof(it->orig_rel32));
                DWORD dummy = 0;
                VirtualProtect(reinterpret_cast<void*>(it->call_addr), 5, old_prot, &dummy);
                FlushInstructionCache(GetCurrentProcess(),
                                      reinterpret_cast<const void*>(it->call_addr), 5);
            }
        }
        patched_.clear();
    }

    size_t count() const { return patched_.size(); }

private:
    uintptr_t game_base_ = 0;
    size_t game_size_ = 0;
    uint8_t* relay_base_ = nullptr;
    size_t relay_used_ = 0;
    std::vector<PatchedSite> patched_;
};

} // namespace payne::hooks
