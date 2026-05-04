#include "packet_capture.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <sched.h>

namespace udplogger {

// Global pointer for signal handler to stop the capture loop
static std::atomic<bool>* g_running_flag = nullptr;

static void signal_handler(int) {
    if (g_running_flag) {
        g_running_flag->store(false, std::memory_order_relaxed);
    }
}

PacketCapture::PacketCapture(const CaptureConfig& config)
    : config_(config)
    , socket_(config.socket_config)
    , logger_(config.log_file_path, config.log_file_size)
{
}

PacketCapture::~PacketCapture() {
    stop();
}

void PacketCapture::run() {
    running_.store(true, std::memory_order_relaxed);
    g_running_flag = &running_;

    // Install signal handlers for graceful shutdown
    struct sigaction sa{};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    // Pin to CPU if configured
    if (config_.cpu_affinity >= 0) {
        pin_to_cpu(config_.cpu_affinity);
    }

    // Receive buffer (stack-allocated for hot path)
    alignas(64) uint8_t recv_buffer[MAX_PACKET_SIZE];

    auto last_stats_time = std::chrono::steady_clock::now();

    std::fprintf(stderr, "[udp_logger] Capture started on %s:%u\n",
                 config_.socket_config.bind_address.c_str(),
                 config_.socket_config.port);
    std::fprintf(stderr, "[udp_logger] Logging to: %s (%.2f MB)\n",
                 config_.log_file_path.c_str(),
                 config_.log_file_size / (1024.0 * 1024.0));

    // === Main Capture Loop ===
    while (running_.load(std::memory_order_relaxed)) {
        PacketHeader header{};

        ssize_t bytes = socket_.receive_packet(header, recv_buffer, sizeof(recv_buffer));

        if (bytes < 0) {
            if (errno == EINTR) {
                continue;  // Interrupted by signal, check running_ flag
            }
            stats_.packets_dropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        // Assign sequence number
        header.sequence_num = sequence_counter_++;

        // Write to mmap'd log file (zero-copy to disk)
        if (!logger_.write_packet(header, recv_buffer, static_cast<size_t>(bytes))) {
            // Log file is full
            std::fprintf(stderr, "[udp_logger] Log file full. Stopping capture.\n");
            break;
        }

        stats_.packets_received.fetch_add(1, std::memory_order_relaxed);
        stats_.bytes_received.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);

        // Periodic statistics reporting
        if (config_.print_stats) {
            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                now - last_stats_time).count();
            if (elapsed >= config_.stats_interval_sec) {
                print_statistics();
                last_stats_time = now;
            }
        }
    }

    // Final flush
    logger_.flush_sync();

    std::fprintf(stderr, "\n[udp_logger] Capture stopped.\n");
    print_statistics();

    g_running_flag = nullptr;
}

void PacketCapture::stop() {
    running_.store(false, std::memory_order_relaxed);
}

void PacketCapture::pin_to_cpu(int cpu) {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu, &cpuset);

    int rc = pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
    if (rc != 0) {
        std::fprintf(stderr, "[udp_logger] Warning: Failed to pin to CPU %d: %s\n",
                     cpu, strerror(rc));
    } else {
        std::fprintf(stderr, "[udp_logger] Pinned capture thread to CPU %d\n", cpu);
    }
}

void PacketCapture::print_statistics() const {
    uint64_t pkts = stats_.packets_received.load(std::memory_order_relaxed);
    uint64_t drops = stats_.packets_dropped.load(std::memory_order_relaxed);
    uint64_t bytes = stats_.bytes_received.load(std::memory_order_relaxed);

    std::fprintf(stderr,
        "[udp_logger] Stats: %lu packets received, %lu dropped, "
        "%.2f MB captured, log %.1f%% full\n",
        pkts, drops,
        bytes / (1024.0 * 1024.0),
        (logger_.bytes_written() * 100.0) / logger_.capacity());
}

} // namespace udplogger
