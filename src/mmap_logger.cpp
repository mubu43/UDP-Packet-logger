#include "mmap_logger.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace udplogger {

MMapLogger::MMapLogger(const std::string& file_path, size_t file_size)
    : file_path_(file_path)
    , file_size_(file_size)
    , fd_(-1)
    , mapped_region_(nullptr)
    , write_offset_(0)
    , last_flush_offset_(0)
{
    // Open/create the log file
    fd_ = open(file_path_.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd_ < 0) {
        throw std::runtime_error(
            std::string("Failed to open log file: ") + strerror(errno));
    }

    // Extend file to desired size (required for mmap)
    if (ftruncate(fd_, static_cast<off_t>(file_size_)) < 0) {
        close(fd_);
        throw std::runtime_error(
            std::string("Failed to set log file size: ") + strerror(errno));
    }

    // Memory-map the file
    // MAP_POPULATE: pre-fault pages to avoid page faults during capture
    mapped_region_ = static_cast<uint8_t*>(
        mmap(nullptr, file_size_, PROT_READ | PROT_WRITE,
             MAP_SHARED | MAP_POPULATE, fd_, 0));

    if (mapped_region_ == MAP_FAILED) {
        close(fd_);
        throw std::runtime_error(
            std::string("Failed to mmap log file: ") + strerror(errno));
    }

    // Advise the kernel on our access pattern: sequential writes
    madvise(mapped_region_, file_size_, MADV_SEQUENTIAL);
}

MMapLogger::~MMapLogger() {
    // Final sync before unmapping
    if (mapped_region_ && mapped_region_ != MAP_FAILED) {
        flush_sync();
        munmap(mapped_region_, file_size_);
    }

    if (fd_ >= 0) {
        // Truncate file to actual data written
        ftruncate(fd_, static_cast<off_t>(write_offset_));
        close(fd_);
    }
}

bool MMapLogger::write_packet(const PacketHeader& header,
                              const uint8_t* payload, size_t payload_len) {
    size_t total_size = sizeof(PacketHeader) + payload_len;

    // Check if we have space
    if (write_offset_ + total_size > file_size_) {
        return false;
    }

    // Write header directly into mapped memory (zero-copy)
    std::memcpy(mapped_region_ + write_offset_, &header, sizeof(PacketHeader));
    write_offset_ += sizeof(PacketHeader);

    // Write payload directly into mapped memory (zero-copy)
    std::memcpy(mapped_region_ + write_offset_, payload, payload_len);
    write_offset_ += payload_len;

    // Check if we've accumulated a full page since last flush
    if (write_offset_ - last_flush_offset_ >= FLUSH_THRESHOLD) {
        flush_async();
    }

    return true;
}

void MMapLogger::flush_async() {
    if (write_offset_ <= last_flush_offset_) {
        return;
    }

    // Align flush range to page boundaries
    size_t flush_start = last_flush_offset_ & ~(PAGE_SIZE - 1);
    size_t flush_end = (write_offset_ + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (flush_end > file_size_) {
        flush_end = file_size_;
    }

    // MS_ASYNC: schedule the flush but don't block
    msync(mapped_region_ + flush_start, flush_end - flush_start, MS_ASYNC);
    last_flush_offset_ = write_offset_;
}

void MMapLogger::flush_sync() {
    if (write_offset_ <= last_flush_offset_) {
        return;
    }

    size_t flush_start = last_flush_offset_ & ~(PAGE_SIZE - 1);
    size_t flush_end = (write_offset_ + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (flush_end > file_size_) {
        flush_end = file_size_;
    }

    // MS_SYNC: block until data is on disk
    msync(mapped_region_ + flush_start, flush_end - flush_start, MS_SYNC);
    last_flush_offset_ = write_offset_;
}

} // namespace udplogger
