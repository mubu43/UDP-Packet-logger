#pragma once

#include "common.h"
#include <cstdint>
#include <string>

namespace udplogger {

/// Configuration for the UDP socket.
struct SocketConfig {
    std::string bind_address = "0.0.0.0";
    uint16_t port = 9000;
    int rcvbuf_size = DEFAULT_RCVBUF_SIZE;
    bool enable_timestamp = true;
    bool enable_busy_poll = false;
    int busy_poll_us = 50;  // microseconds to busy-poll
};

/// UDPSocket manages a high-performance UDP socket configured for
/// zero-copy packet capture with kernel timestamps.
class UDPSocket {
public:
    explicit UDPSocket(const SocketConfig& config);
    ~UDPSocket();

    // Non-copyable
    UDPSocket(const UDPSocket&) = delete;
    UDPSocket& operator=(const UDPSocket&) = delete;

    /// Receive a single packet using recvmsg().
    /// Populates the header with timestamp and metadata, and writes
    /// payload data into the provided buffer.
    /// @param header Output: filled with packet metadata
    /// @param buffer Output: receives the packet payload
    /// @param buffer_size Size of the provided buffer
    /// @return Number of bytes received, or -1 on error
    ssize_t receive_packet(PacketHeader& header, uint8_t* buffer, size_t buffer_size);

    /// Get the raw socket file descriptor.
    int fd() const { return sockfd_; }

private:
    void configure_socket();

    int sockfd_;
    SocketConfig config_;
};

} // namespace udplogger
