#pragma once

#include "common.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <atomic>

namespace udplogger {

/// MMapLogger manages a memory-mapped file for zero-copy packet logging.
/// Packets are written directly into the mapped region without intermediate copies.
/// Writes are batched to 4KB page boundaries and flushed asynchronously.
class MMapLogger {
public:
    /// Create an MMapLogger targeting the given file path with specified capacity.
    /// @param file_path Path to the log file (will be created/truncated)
    /// @param file_size Total size of the mapped region in bytes
    explicit MMapLogger(const std::string& file_path, size_t file_size = DEFAULT_LOG_FILE_SIZE);

    ~MMapLogger();

    // Non-copyable, non-movable (owns mmap region)
    MMapLogger(const MMapLogger&) = delete;
    MMapLogger& operator=(const MMapLogger&) = delete;

    /// Write a packet (header + payload) into the mapped region.
    /// @param header The packet metadata
    /// @param payload Pointer to the packet payload data
    /// @param payload_len Length of the payload
    /// @return true if written successfully, false if log is full
    bool write_packet(const PacketHeader& header, const uint8_t* payload, size_t payload_len);

    /// Flush pending writes to disk asynchronously (non-blocking).
    void flush_async();

    /// Flush pending writes to disk synchronously (blocking).
    void flush_sync();

    /// Get the current write offset (bytes written so far).
    size_t bytes_written() const { return write_offset_; }

    /// Get total capacity.
    size_t capacity() const { return file_size_; }

    /// Check if the log file is full.
    bool is_full() const { return write_offset_ >= file_size_; }

private:
    std::string file_path_;
    size_t file_size_;
    int fd_;
    uint8_t* mapped_region_;
    size_t write_offset_;
    size_t last_flush_offset_;
};

} // namespace udplogger
