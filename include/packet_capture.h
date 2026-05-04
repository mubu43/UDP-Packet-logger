#pragma once

#include "common.h"
#include "udp_socket.h"
#include "mmap_logger.h"
#include <atomic>
#include <cstdint>
#include <string>

namespace udplogger {

/// Statistics tracked during packet capture.
struct CaptureStats {
    std::atomic<uint64_t> packets_received{0};
    std::atomic<uint64_t> packets_dropped{0};
    std::atomic<uint64_t> bytes_received{0};
    std::atomic<uint64_t> flushes_performed{0};
};

/// Configuration for the packet capture engine.
struct CaptureConfig {
    SocketConfig socket_config;
    std::string log_file_path = "packets.log";
    size_t log_file_size = DEFAULT_LOG_FILE_SIZE;
    int cpu_affinity = -1;  // -1 means no pinning
    bool print_stats = true;
    int stats_interval_sec = 5;
};

/// PacketCapture is the main engine that ties together the UDP socket
/// and the MMap logger into a high-performance capture loop.
class PacketCapture {
public:
    explicit PacketCapture(const CaptureConfig& config);
    ~PacketCapture();

    /// Start the capture loop. Blocks until stop() is called.
    void run();

    /// Signal the capture loop to stop gracefully.
    void stop();

    /// Get current capture statistics.
    const CaptureStats& stats() const { return stats_; }

private:
    void pin_to_cpu(int cpu);
    void print_statistics() const;

    CaptureConfig config_;
    UDPSocket socket_;
    MMapLogger logger_;
    CaptureStats stats_;
    std::atomic<bool> running_{false};
    uint64_t sequence_counter_{0};
};

} // namespace udplogger
