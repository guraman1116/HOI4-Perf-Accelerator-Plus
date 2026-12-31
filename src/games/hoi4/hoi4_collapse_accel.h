#pragma once
#include <cstdint>

namespace hoi4_sim {

struct CollapseAccelContext {
    using FnTagGetCountry  = const uint8_t*(__fastcall*)(const uint32_t* tag_ptr);
    using FnPreFlush       = void(*)();

    const uint8_t* const* gamestate_slot        = nullptr;
    FnTagGetCountry       tag_get_country_fn    = nullptr;
    FnPreFlush            pre_theatre_flush_fn  = nullptr;
    uint32_t              off_gs_tag_to_idx     = 0u;
    uint32_t              main_thread_id        = 0u;
    bool (*install_area_batch)(uintptr_t) = nullptr;
};

bool InitCollapseAccel(uintptr_t host_base, const CollapseAccelContext& ctx);

void SetCollapseMainThreadId(uint32_t tid) noexcept;
uint32_t GetCollapseMainThreadId() noexcept;

void RunWithCollapseTheatreBundle(void (*body)(void*), void* ctx);
uint64_t RunWithCollapseTheatreBundleU64(uint64_t (*body)(void*), void* ctx);

bool RunCollapseAccelUnitTests();

}
