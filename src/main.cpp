#include "packet_capture.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <getopt.h>

static void print_usage(const char* program) {
    std::fprintf(stderr,
        "Zero-Copy UDP Packet Logger\n"
        "Usage: %s [OPTIONS]\n\n"
        "Options:\n"
        "  -a, --address ADDR     Bind address (default: 0.0.0.0)\n"
        "  -p, --port PORT        UDP port to listen on (default: 9000)\n"
        "  -o, --output FILE      Output log file (default: packets.log)\n"
        "  -s, --size MB          Log file size in MB (default: 1024)\n"
        "  -c, --cpu CPU          Pin capture thread to CPU core\n"
        "  -b, --busy-poll US     Enable busy polling (microseconds)\n"
        "  -r, --rcvbuf MB        Socket receive buffer in MB (default: 64)\n"
        "  -q, --quiet            Disable periodic stats output\n"
        "  -h, --help             Show this help message\n\n"
        "Example:\n"
        "  %s -p 9000 -o market_data.log -s 2048 -c 3\n\n"
        "Stop with Ctrl+C (SIGINT) or SIGTERM.\n",
        program, program);
}

int main(int argc, char* argv[]) {
    udplogger::CaptureConfig config;

    static struct option long_options[] = {
        {"address",    required_argument, nullptr, 'a'},
        {"port",       required_argument, nullptr, 'p'},
        {"output",     required_argument, nullptr, 'o'},
        {"size",       required_argument, nullptr, 's'},
        {"cpu",        required_argument, nullptr, 'c'},
        {"busy-poll",  required_argument, nullptr, 'b'},
        {"rcvbuf",     required_argument, nullptr, 'r'},
        {"quiet",      no_argument,       nullptr, 'q'},
        {"help",       no_argument,       nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "a:p:o:s:c:b:r:qh", long_options, nullptr)) != -1) {
        switch (opt) {
        case 'a':
            config.socket_config.bind_address = optarg;
            break;
        case 'p':
            config.socket_config.port = static_cast<uint16_t>(std::atoi(optarg));
            break;
        case 'o':
            config.log_file_path = optarg;
            break;
        case 's':
            config.log_file_size = static_cast<size_t>(std::atol(optarg)) * 1024 * 1024;
            break;
        case 'c':
            config.cpu_affinity = std::atoi(optarg);
            break;
        case 'b':
            config.socket_config.enable_busy_poll = true;
            config.socket_config.busy_poll_us = std::atoi(optarg);
            break;
        case 'r':
            config.socket_config.rcvbuf_size = std::atoi(optarg) * 1024 * 1024;
            break;
        case 'q':
            config.print_stats = false;
            break;
        case 'h':
            print_usage(argv[0]);
            return 0;
        default:
            print_usage(argv[0]);
            return 1;
        }
    }

    try {
        udplogger::PacketCapture capture(config);
        capture.run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[udp_logger] Fatal error: %s\n", e.what());
        return 1;
    }

    return 0;
}
