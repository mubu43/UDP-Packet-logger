#include "udp_socket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <linux/net_tstamp.h>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace udplogger {

UDPSocket::UDPSocket(const SocketConfig& config)
    : sockfd_(-1)
    , config_(config)
{
    // Create UDP socket
    sockfd_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd_ < 0) {
        throw std::runtime_error(
            std::string("Failed to create socket: ") + strerror(errno));
    }

    configure_socket();

    // Bind to address
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config_.port);

    if (inet_pton(AF_INET, config_.bind_address.c_str(), &addr.sin_addr) <= 0) {
        close(sockfd_);
        throw std::runtime_error("Invalid bind address: " + config_.bind_address);
    }

    if (bind(sockfd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        close(sockfd_);
        throw std::runtime_error(
            std::string("Failed to bind socket: ") + strerror(errno));
    }
}

UDPSocket::~UDPSocket() {
    if (sockfd_ >= 0) {
        close(sockfd_);
    }
}

void UDPSocket::configure_socket() {
    // Set large receive buffer to handle bursts without dropping
    int rcvbuf = config_.rcvbuf_size;
    if (setsockopt(sockfd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf)) < 0) {
        // Try SO_RCVBUFFORCE if we have CAP_NET_ADMIN
        if (setsockopt(sockfd_, SOL_SOCKET, SO_RCVBUFFORCE, &rcvbuf, sizeof(rcvbuf)) < 0) {
            // Non-fatal: kernel will cap at /proc/sys/net/core/rmem_max
        }
    }

    // Enable kernel timestamps on received packets
    if (config_.enable_timestamp) {
        int ts_flags = SOF_TIMESTAMPING_RX_SOFTWARE | SOF_TIMESTAMPING_SOFTWARE;
        if (setsockopt(sockfd_, SOL_SOCKET, SO_TIMESTAMPING,
                       &ts_flags, sizeof(ts_flags)) < 0) {
            // Fallback: try SO_TIMESTAMP (microsecond resolution)
            int enable = 1;
            setsockopt(sockfd_, SOL_SOCKET, SO_TIMESTAMP, &enable, sizeof(enable));
        }
    }

    // Enable busy polling: the kernel will spin-wait for packets
    // instead of sleeping, reducing latency
    if (config_.enable_busy_poll) {
        int busy_poll = config_.busy_poll_us;
        setsockopt(sockfd_, SOL_SOCKET, SO_BUSY_POLL, &busy_poll, sizeof(busy_poll));
    }
}

ssize_t UDPSocket::receive_packet(PacketHeader& header,
                                   uint8_t* buffer, size_t buffer_size) {
    // Setup scatter/gather for recvmsg
    struct iovec iov{};
    iov.iov_base = buffer;
    iov.iov_len = buffer_size;

    // Control message buffer for ancillary data (timestamps)
    alignas(struct cmsghdr) char control_buf[256];

    struct sockaddr_in src_addr{};
    struct msghdr msg{};
    msg.msg_name = &src_addr;
    msg.msg_namelen = sizeof(src_addr);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control_buf;
    msg.msg_controllen = sizeof(control_buf);

    ssize_t bytes = recvmsg(sockfd_, &msg, 0);
    if (bytes < 0) {
        return -1;
    }

    // Fill header metadata
    header.packet_len = static_cast<uint32_t>(bytes);
    header.capture_len = static_cast<uint32_t>(bytes);
    header.src_ip = src_addr.sin_addr.s_addr;
    header.src_port = src_addr.sin_port;

    // Extract timestamp from ancillary data
    header.timestamp_ns = 0;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
         cmsg != nullptr;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {

        if (cmsg->cmsg_level == SOL_SOCKET) {
            if (cmsg->cmsg_type == SO_TIMESTAMPING) {
                // SO_TIMESTAMPING provides 3 timespec structs
                auto* ts = reinterpret_cast<struct timespec*>(CMSG_DATA(cmsg));
                // Use software timestamp (index 0)
                header.timestamp_ns = static_cast<uint64_t>(ts[0].tv_sec) * 1'000'000'000ULL
                                    + static_cast<uint64_t>(ts[0].tv_nsec);
            } else if (cmsg->cmsg_type == SO_TIMESTAMP) {
                // SO_TIMESTAMP provides a timeval
                auto* tv = reinterpret_cast<struct timeval*>(CMSG_DATA(cmsg));
                header.timestamp_ns = static_cast<uint64_t>(tv->tv_sec) * 1'000'000'000ULL
                                    + static_cast<uint64_t>(tv->tv_usec) * 1000ULL;
            }
        }
    }

    // If no kernel timestamp available, use clock_gettime as fallback
    if (header.timestamp_ns == 0) {
        struct timespec now{};
        clock_gettime(CLOCK_REALTIME, &now);
        header.timestamp_ns = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000ULL
                            + static_cast<uint64_t>(now.tv_nsec);
    }

    return bytes;
}

} // namespace udplogger
