#pragma once

#include <atomic>
#include <cstdint>

/** Unit quaternion, OpenXR convention (right-handed, +Y up, -Z forward). */
struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

inline Quat multiply(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline Quat conjugate(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }

/**
 * Single-writer (XR thread) / single-reader (audio callback) head orientation.
 * Seqlock: lock-free and wait-free for the reader in practice, so it is safe in
 * the real-time audio callback.
 */
class SharedHeadPose {
public:
    void store(const Quat& q) {
        const uint32_t seq = sequence_.load(std::memory_order_relaxed);
        sequence_.store(seq + 1, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        x_.store(q.x, std::memory_order_relaxed);
        y_.store(q.y, std::memory_order_relaxed);
        z_.store(q.z, std::memory_order_relaxed);
        w_.store(q.w, std::memory_order_relaxed);
        sequence_.store(seq + 2, std::memory_order_release);
    }

    Quat load() const {
        Quat q;
        uint32_t before = 0;
        uint32_t after = 0;
        do {
            before = sequence_.load(std::memory_order_acquire);
            q.x = x_.load(std::memory_order_relaxed);
            q.y = y_.load(std::memory_order_relaxed);
            q.z = z_.load(std::memory_order_relaxed);
            q.w = w_.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            after = sequence_.load(std::memory_order_relaxed);
        } while (before != after || (before & 1u) != 0u);
        return q;
    }

private:
    std::atomic<uint32_t> sequence_{0};
    std::atomic<float> x_{0.0f};
    std::atomic<float> y_{0.0f};
    std::atomic<float> z_{0.0f};
    std::atomic<float> w_{1.0f};
};
