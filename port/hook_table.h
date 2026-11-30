#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

template <uint32_t Bits> class hook_table {
public:
    static constexpr uint32_t k_size = 1u << Bits;

    uint32_t find(uint32_t function) const
    {
        if (__builtin_expect(!function, 0)) return 0;
        for (uint32_t i = slot(function);; i = (i + 1u) & (k_size - 1u)) {
            const uint64_t h = m_slots[i].load(std::memory_order_acquire);
            if (__builtin_expect(!h, 1)) return 0;
            if (__builtin_expect((uint32_t)(h >> 32) == function, 0)) return (uint32_t)h;
        }
    }

    void link(uint32_t function, uint32_t id)
    {
        if (!function) return;
        const std::lock_guard<std::mutex> hold(m_lock);
        uint32_t s = slot(function);
        for (uint32_t n = 0; n < k_size; ++n, s = (s + 1u) & (k_size - 1u)) {
            const uint64_t cur = m_slots[s].load(std::memory_order_relaxed);
            if (cur && (uint32_t)(cur >> 32) != function) continue;
            if (!cur) {
                if (m_used >= k_size - 1u) return;
                ++m_used;
            }
            m_slots[s].store((uint64_t)function << 32 | id, std::memory_order_release);
            return;
        }
    }

private:
    static uint32_t slot(uint32_t function) { return (function * 0x9E3779B1u) >> (32u - Bits); }

    std::atomic<uint64_t> m_slots[k_size]{};
    std::mutex m_lock;
    uint32_t m_used = 0;
};
