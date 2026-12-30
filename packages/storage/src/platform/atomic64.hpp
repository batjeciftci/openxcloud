// 64-bit atomic wrappers that avoid WebAssembly i64.atomic.* opcodes on Emscripten fastcomp
// (older Chromium 69 / Tizen 5.5 ARM32 V8 rejects i64.atomic.* at compile time).
// Non-Emscripten builds wrap std::atomic directly with zero overhead.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#if defined(__EMSCRIPTEN__)
#include <emscripten/threading.h>
#endif

namespace xs {

namespace detail {

inline uint64_t i64_to_u64_bits(int64_t value) noexcept {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

inline int64_t u64_bits_to_i64(uint64_t bits) noexcept {
    int64_t value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

}  // namespace detail

class AtomicU64 {
public:
    constexpr AtomicU64() noexcept = default;
    constexpr explicit AtomicU64(uint64_t desired) noexcept : value_(desired) {}

    AtomicU64(const AtomicU64 &) = delete;
    AtomicU64 &operator=(const AtomicU64 &) = delete;

#if defined(__EMSCRIPTEN__)
    uint64_t load(std::memory_order = std::memory_order_seq_cst) const noexcept {
        return emscripten_atomic_load_u64(&value_);
    }

    void store(uint64_t desired, std::memory_order = std::memory_order_seq_cst) noexcept {
        emscripten_atomic_store_u64(&value_, desired);
    }

    uint64_t fetch_add(uint64_t delta, std::memory_order = std::memory_order_seq_cst) noexcept {
        return emscripten_atomic_add_u64(&value_, delta);
    }

    uint64_t fetch_sub(uint64_t delta, std::memory_order = std::memory_order_seq_cst) noexcept {
        return emscripten_atomic_sub_u64(&value_, delta);
    }

    uint64_t exchange(uint64_t desired, std::memory_order = std::memory_order_seq_cst) noexcept {
        return emscripten_atomic_exchange_u64(&value_, desired);
    }

    bool compare_exchange_strong(uint64_t &expected, uint64_t desired,
                                 std::memory_order = std::memory_order_seq_cst) noexcept {
        const uint64_t prev = emscripten_atomic_cas_u64(&value_, expected, desired);
        if (prev == expected) return true;
        expected = prev;
        return false;
    }

    bool compare_exchange_strong(uint64_t &expected, uint64_t desired,
                                 std::memory_order success,
                                 std::memory_order /*failure*/) noexcept {
        return compare_exchange_strong(expected, desired, success);
    }

    bool compare_exchange_weak(uint64_t &expected, uint64_t desired,
                               std::memory_order order = std::memory_order_seq_cst) noexcept {
        return compare_exchange_strong(expected, desired, order);
    }

    bool compare_exchange_weak(uint64_t &expected, uint64_t desired,
                               std::memory_order success,
                               std::memory_order failure) noexcept {
        return compare_exchange_strong(expected, desired, success, failure);
    }
#else
    uint64_t load(std::memory_order order = std::memory_order_seq_cst) const noexcept {
        return value_.load(order);
    }

    void store(uint64_t desired, std::memory_order order = std::memory_order_seq_cst) noexcept {
        value_.store(desired, order);
    }

    uint64_t fetch_add(uint64_t delta,
                       std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.fetch_add(delta, order);
    }

    uint64_t fetch_sub(uint64_t delta,
                       std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.fetch_sub(delta, order);
    }

    uint64_t exchange(uint64_t desired,
                      std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.exchange(desired, order);
    }

    bool compare_exchange_strong(uint64_t &expected, uint64_t desired,
                                 std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.compare_exchange_strong(expected, desired, order);
    }

    bool compare_exchange_strong(uint64_t &expected, uint64_t desired,
                                 std::memory_order success,
                                 std::memory_order failure) noexcept {
        return value_.compare_exchange_strong(expected, desired, success, failure);
    }

    bool compare_exchange_weak(uint64_t &expected, uint64_t desired,
                               std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.compare_exchange_weak(expected, desired, order);
    }

    bool compare_exchange_weak(uint64_t &expected, uint64_t desired,
                               std::memory_order success,
                               std::memory_order failure) noexcept {
        return value_.compare_exchange_weak(expected, desired, success, failure);
    }
#endif

    operator uint64_t() const noexcept { return load(); }
    uint64_t operator=(uint64_t desired) noexcept {
        store(desired);
        return desired;
    }
    uint64_t operator++() noexcept { return fetch_add(1) + 1; }
    uint64_t operator++(int) noexcept { return fetch_add(1); }
    uint64_t operator--() noexcept { return fetch_sub(1) - 1; }
    uint64_t operator--(int) noexcept { return fetch_sub(1); }
    uint64_t operator+=(uint64_t delta) noexcept { return fetch_add(delta) + delta; }
    uint64_t operator-=(uint64_t delta) noexcept { return fetch_sub(delta) - delta; }

private:
#if defined(__EMSCRIPTEN__)
    alignas(8) uint64_t value_ = 0;
#else
    std::atomic<uint64_t> value_{0};
#endif
};

class AtomicI64 {
public:
    constexpr AtomicI64() noexcept = default;
#if defined(__EMSCRIPTEN__)
    constexpr explicit AtomicI64(int64_t desired) noexcept : bits_(static_cast<uint64_t>(desired)) {}
#else
    constexpr explicit AtomicI64(int64_t desired) noexcept : value_(desired) {}
#endif

    AtomicI64(const AtomicI64 &) = delete;
    AtomicI64 &operator=(const AtomicI64 &) = delete;

#if defined(__EMSCRIPTEN__)
    int64_t load(std::memory_order order = std::memory_order_seq_cst) const noexcept {
        return detail::u64_bits_to_i64(bits_.load(order));
    }

    void store(int64_t desired, std::memory_order order = std::memory_order_seq_cst) noexcept {
        bits_.store(detail::i64_to_u64_bits(desired), order);
    }

    int64_t fetch_add(int64_t delta,
                      std::memory_order order = std::memory_order_seq_cst) noexcept {
        return detail::u64_bits_to_i64(bits_.fetch_add(detail::i64_to_u64_bits(delta), order));
    }

    int64_t fetch_sub(int64_t delta,
                      std::memory_order order = std::memory_order_seq_cst) noexcept {
        return detail::u64_bits_to_i64(bits_.fetch_sub(detail::i64_to_u64_bits(delta), order));
    }

    int64_t exchange(int64_t desired,
                     std::memory_order order = std::memory_order_seq_cst) noexcept {
        return detail::u64_bits_to_i64(bits_.exchange(detail::i64_to_u64_bits(desired), order));
    }

    bool compare_exchange_strong(int64_t &expected, int64_t desired,
                                 std::memory_order order = std::memory_order_seq_cst) noexcept {
        uint64_t expected_bits = detail::i64_to_u64_bits(expected);
        const bool ok =
            bits_.compare_exchange_strong(expected_bits, detail::i64_to_u64_bits(desired), order);
        if (!ok) expected = detail::u64_bits_to_i64(expected_bits);
        return ok;
    }

    bool compare_exchange_strong(int64_t &expected, int64_t desired,
                                 std::memory_order success,
                                 std::memory_order failure) noexcept {
        uint64_t expected_bits = detail::i64_to_u64_bits(expected);
        const bool ok = bits_.compare_exchange_strong(
            expected_bits, detail::i64_to_u64_bits(desired), success, failure);
        if (!ok) expected = detail::u64_bits_to_i64(expected_bits);
        return ok;
    }

    bool compare_exchange_weak(int64_t &expected, int64_t desired,
                               std::memory_order order = std::memory_order_seq_cst) noexcept {
        return compare_exchange_strong(expected, desired, order);
    }

    bool compare_exchange_weak(int64_t &expected, int64_t desired,
                               std::memory_order success,
                               std::memory_order failure) noexcept {
        return compare_exchange_strong(expected, desired, success, failure);
    }
#else
    int64_t load(std::memory_order order = std::memory_order_seq_cst) const noexcept {
        return value_.load(order);
    }

    void store(int64_t desired, std::memory_order order = std::memory_order_seq_cst) noexcept {
        value_.store(desired, order);
    }

    int64_t fetch_add(int64_t delta,
                      std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.fetch_add(delta, order);
    }

    int64_t fetch_sub(int64_t delta,
                      std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.fetch_sub(delta, order);
    }

    int64_t exchange(int64_t desired,
                     std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.exchange(desired, order);
    }

    bool compare_exchange_strong(int64_t &expected, int64_t desired,
                                 std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.compare_exchange_strong(expected, desired, order);
    }

    bool compare_exchange_strong(int64_t &expected, int64_t desired,
                                 std::memory_order success,
                                 std::memory_order failure) noexcept {
        return value_.compare_exchange_strong(expected, desired, success, failure);
    }

    bool compare_exchange_weak(int64_t &expected, int64_t desired,
                               std::memory_order order = std::memory_order_seq_cst) noexcept {
        return value_.compare_exchange_weak(expected, desired, order);
    }

    bool compare_exchange_weak(int64_t &expected, int64_t desired,
                               std::memory_order success,
                               std::memory_order failure) noexcept {
        return value_.compare_exchange_weak(expected, desired, success, failure);
    }
#endif

    operator int64_t() const noexcept { return load(); }
    int64_t operator=(int64_t desired) noexcept {
        store(desired);
        return desired;
    }
    int64_t operator++() noexcept { return fetch_add(1) + 1; }
    int64_t operator++(int) noexcept { return fetch_add(1); }
    int64_t operator--() noexcept { return fetch_sub(1) - 1; }
    int64_t operator--(int) noexcept { return fetch_sub(1); }
    int64_t operator+=(int64_t delta) noexcept { return fetch_add(delta) + delta; }
    int64_t operator-=(int64_t delta) noexcept { return fetch_sub(delta) - delta; }

private:
#if defined(__EMSCRIPTEN__)
    AtomicU64 bits_{0};
#else
    std::atomic<int64_t> value_{0};
#endif
};

}  // namespace xs
