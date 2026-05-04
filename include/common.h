#pragma once

#include <cstdint>
#include <cstring>

namespace udplogger {

// Cache-line aligned to prevent false sharing with DMA/other threads
struct alignas(64) PacketHeader {
    uint64_t timestamp_ns;   // Kernel-provided SO_TIMESTAMP in nanoseconds
    uint32_t packet_len;     // Actual payload length
    uint32_t capture_len;    // Captured length (may be less if truncated)
    uint64_t sequence_num;   // Monotonically increasing sequence for ordering
    uint32_t src_ip;         // Source IP (network byte order)
    uint16_t src_port;       // Source port (network byte order)
    uint16_t _padding;       // Align to 32 bytes
};

static_assert(sizeof(PacketHeader) == 32, "PacketHeader must be 32 bytes");

// Maximum UDP payload we'll capture
constexpr size_t MAX_PACKET_SIZE = 65535;

// Page size for batching writes
constexpr size_t PAGE_SIZE = 4096;

// Default receive buffer size (64MB)
constexpr int DEFAULT_RCVBUF_SIZE = 64 * 1024 * 1024;

// Default mmap file size (1GB)
constexpr size_t DEFAULT_LOG_FILE_SIZE = 1ULL * 1024 * 1024 * 1024;

// Batch threshold: flush when this many bytes are pending
constexpr size_t FLUSH_THRESHOLD = PAGE_SIZE;

} // namespace udplogger
