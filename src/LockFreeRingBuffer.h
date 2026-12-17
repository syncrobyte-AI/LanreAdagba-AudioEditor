#pragma once
#include <atomic>
#include <vector>
#include <algorithm>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4324) // structure was padded due to alignment specifier
#endif

// High-performance, lock-free, single-producer single-consumer (SPSC) ring buffer for floats.
// This is used to transfer audio samples between the file reader / processing threads and the real-time WASAPI callback.
class LockFreeRingBuffer {
public:
    explicit LockFreeRingBuffer(size_t capacity) {
        // Enforce capacity to be a power of two for high-performance wrapping
        m_capacity = 1;
        while (m_capacity < capacity) {
            m_capacity <<= 1;
        }
        m_buffer.resize(m_capacity, 0.0f);
        m_mask = m_capacity - 1;
        m_writeIndex.store(0, std::memory_order_relaxed);
        m_readIndex.store(0, std::memory_order_relaxed);
    }

    ~LockFreeRingBuffer() = default;

    // Non-copyable, non-movable
    LockFreeRingBuffer(const LockFreeRingBuffer&) = delete;
    LockFreeRingBuffer& operator=(const LockFreeRingBuffer&) = delete;

    // Get number of slots currently writable
    size_t getWritable() const {
        size_t w = m_writeIndex.load(std::memory_order_relaxed);
        size_t r = m_readIndex.load(std::memory_order_acquire);
        // Note: m_capacity - 1 is the actual maximum writable slots to distinguish between empty and full
        return m_capacity - 1 - (w - r);
    }

    // Get number of slots currently readable
    size_t getReadable() const {
        size_t w = m_writeIndex.load(std::memory_order_acquire);
        size_t r = m_readIndex.load(std::memory_order_relaxed);
        return w - r;
    }

    // Write data to the buffer. Only called by the Producer thread (e.g. GUI or background thread).
    size_t write(const float* data, size_t count) {
        if (!data || count == 0) return 0;

        size_t w = m_writeIndex.load(std::memory_order_relaxed);
        size_t r = m_readIndex.load(std::memory_order_acquire);
        size_t available = m_capacity - 1 - (w - r);
        size_t toWrite = std::min(count, available);

        for (size_t i = 0; i < toWrite; ++i) {
            m_buffer[(w + i) & m_mask] = data[i];
        }

        m_writeIndex.store(w + toWrite, std::memory_order_release);
        return toWrite;
    }

    // Read data from the buffer. Only called by the Consumer thread (e.g. WASAPI real-time thread).
    size_t read(float* data, size_t count) {
        if (!data || count == 0) return 0;

        size_t w = m_writeIndex.load(std::memory_order_acquire);
        size_t r = m_readIndex.load(std::memory_order_relaxed);
        size_t available = w - r;
        size_t toRead = std::min(count, available);

        for (size_t i = 0; i < toRead; ++i) {
            data[i] = m_buffer[(r + i) & m_mask];
        }

        m_readIndex.store(r + toRead, std::memory_order_release);
        return toRead;
    }

    // Safely discard elements from the read pointer. Only called by the consumer/playback thread.
    size_t skip(size_t count) {
        size_t w = m_writeIndex.load(std::memory_order_acquire);
        size_t r = m_readIndex.load(std::memory_order_relaxed);
        size_t available = w - r;
        size_t toSkip = std::min(count, available);

        m_readIndex.store(r + toSkip, std::memory_order_release);
        return toSkip;
    }

    // Clear the buffer. Must be called when no threads are actively pushing or pulling (e.g., when stopped or seeking).
    void clear() {
        m_writeIndex.store(0, std::memory_order_relaxed);
        m_readIndex.store(0, std::memory_order_relaxed);
        std::fill(m_buffer.begin(), m_buffer.end(), 0.0f);
    }

    size_t getCapacity() const {
        return m_capacity;
    }

private:
    std::vector<float> m_buffer;
    size_t m_capacity;
    size_t m_mask;

    // Prevent false sharing by aligning atomic pointers to cache-line boundaries (64 bytes)
    alignas(64) std::atomic<size_t> m_writeIndex;
    alignas(64) std::atomic<size_t> m_readIndex;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif
