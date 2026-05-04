/// UDP Traffic Generator for testing the Zero-Copy UDP Packet Logger.
/// Sends configurable high-frequency UDP packets to a target address.

#include <arpa/inet.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <getopt.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile bool g_running = true;

static void signal_handler(int) {
    g_running = false;
}

struct GeneratorConfig {
    const char* target_ip = "127.0.0.1";
    uint16_t target_port = 9000;
    size_t packet_size = 512;        // bytes per packet
    uint64_t packets_per_sec = 100000; // target rate
    uint64_t total_packets = 0;      // 0 = unlimited
};

// Simulated market data payload
struct alignas(8) MarketDataPacket {
    uint64_t sequence;
    uint64_t timestamp_ns;
    char symbol[8];
    double bid_price;
    double ask_price;
    uint32_t bid_size;
    uint32_t ask_size;
};

static void print_usage(const char* program) {
    std::fprintf(stderr,
        "UDP Traffic Generator\n"
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  -t, --target IP        Target IP (default: 127.0.0.1)\n"
        "  -p, --port PORT        Target port (default: 9000)\n"
        "  -s, --size BYTES       Packet payload size (default: 512)\n"
        "  -r, --rate PPS         Packets per second (default: 100000)\n"
        "  -n, --count N          Total packets to send (0=unlimited)\n"
        "  -h, --help             Show this help\n\n"
        "Example:\n"
        "  %s -t 127.0.0.1 -p 9000 -r 500000 -s 256\n",
        program, program);
}

int main(int argc, char* argv[]) {
    GeneratorConfig config;

    static struct option long_options[] = {
        {"target", required_argument, nullptr, 't'},
        {"port",   required_argument, nullptr, 'p'},
        {"size",   required_argument, nullptr, 's'},
        {"rate",   required_argument, nullptr, 'r'},
        {"count",  required_argument, nullptr, 'n'},
        {"help",   no_argument,       nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "t:p:s:r:n:h", long_options, nullptr)) != -1) {
        switch (opt) {
        case 't': config.target_ip = optarg; break;
        case 'p': config.target_port = static_cast<uint16_t>(atoi(optarg)); break;
        case 's': config.packet_size = static_cast<size_t>(atol(optarg)); break;
        case 'r': config.packets_per_sec = static_cast<uint64_t>(atol(optarg)); break;
        case 'n': config.total_packets = static_cast<uint64_t>(atol(optarg)); break;
        case 'h': print_usage(argv[0]); return 0;
        default:  print_usage(argv[0]); return 1;
        }
    }

    // Setup signal handler
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    // Create socket
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(config.target_port);
    if (inet_pton(AF_INET, config.target_ip, &dest.sin_addr) <= 0) {
        std::fprintf(stderr, "Invalid target IP: %s\n", config.target_ip);
        return 1;
    }

    // Prepare payload buffer
    std::vector<uint8_t> payload(config.packet_size, 0);

    // Calculate inter-packet delay
    uint64_t delay_ns = (config.packets_per_sec > 0)
        ? 1'000'000'000ULL / config.packets_per_sec
        : 0;

    std::fprintf(stderr, "Sending to %s:%u, size=%zu, rate=%lu pps, delay=%lu ns\n",
                 config.target_ip, config.target_port,
                 config.packet_size, config.packets_per_sec, delay_ns);

    uint64_t packets_sent = 0;
    uint64_t bytes_sent = 0;
    auto start_time = std::chrono::steady_clock::now();
    auto last_report = start_time;

    struct timespec sleep_time{};
    sleep_time.tv_sec = 0;
    sleep_time.tv_nsec = static_cast<long>(delay_ns);

    while (g_running) {
        if (config.total_packets > 0 && packets_sent >= config.total_packets) {
            break;
        }

        // Fill payload with simulated market data
        if (config.packet_size >= sizeof(MarketDataPacket)) {
            auto* md = reinterpret_cast<MarketDataPacket*>(payload.data());
            md->sequence = packets_sent;
            struct timespec now{};
            clock_gettime(CLOCK_REALTIME, &now);
            md->timestamp_ns = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000ULL
                             + static_cast<uint64_t>(now.tv_nsec);
            std::memcpy(md->symbol, "AAPL\0\0\0\0", 8);
            md->bid_price = 150.25 + (packets_sent % 100) * 0.01;
            md->ask_price = md->bid_price + 0.01;
            md->bid_size = 100 + (packets_sent % 50);
            md->ask_size = 100 + (packets_sent % 30);
        } else {
            // Just write sequence number
            std::memcpy(payload.data(), &packets_sent, sizeof(packets_sent));
        }

        ssize_t sent = sendto(sockfd, payload.data(), config.packet_size, 0,
                              reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest));

        if (sent > 0) {
            packets_sent++;
            bytes_sent += static_cast<uint64_t>(sent);
        }

        // Rate limiting via nanosleep
        if (delay_ns > 0) {
            nanosleep(&sleep_time, nullptr);
        }

        // Periodic report
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_report).count();
        if (elapsed >= 2) {
            auto total_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - start_time).count();
            double actual_rate = (total_elapsed > 0)
                ? packets_sent * 1000.0 / total_elapsed
                : 0;
            std::fprintf(stderr, "  Sent: %lu packets (%.2f MB), actual rate: %.0f pps\n",
                         packets_sent, bytes_sent / (1024.0 * 1024.0), actual_rate);
            last_report = now;
        }
    }

    close(sockfd);

    auto end_time = std::chrono::steady_clock::now();
    auto duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        end_time - start_time).count();

    std::fprintf(stderr, "\nDone. Sent %lu packets (%.2f MB) in %.2f seconds\n",
                 packets_sent, bytes_sent / (1024.0 * 1024.0), duration_ms / 1000.0);
    if (duration_ms > 0) {
        std::fprintf(stderr, "Average rate: %.0f packets/sec\n",
                     packets_sent * 1000.0 / duration_ms);
    }

    return 0;
}
