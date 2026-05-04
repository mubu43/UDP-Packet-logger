# Zero-Copy UDP Packet Logger

A high-performance UDP packet capture and logging system built in C++20. It captures high-frequency UDP traffic (e.g., market data feeds) and writes packets to disk with minimal CPU overhead using zero-copy techniques: `mmap`, `recvmsg`, kernel timestamps, and page-aligned batched flushing.

---

## Table of Contents

1. [Software Architecture](#software-architecture)
2. [End-to-End Data Flow](#end-to-end-data-flow)
3. [Component Deep Dive](#component-deep-dive)
4. [Building the Project](#building-the-project)
5. [Running the Logger](#running-the-logger)
6. [Building From Scratch Guide](#building-from-scratch-guide)
7. [Performance Tuning](#performance-tuning)
8. [Testing and Verification](#testing-and-verification)

---

## Software Architecture

```
┌─────────────────────────────────────────────────────────────────────┐
│                        PacketCapture (Engine)                        │
│                                                                     │
│  Orchestrates the capture loop. Owns the socket and logger.         │
│  Handles signal-based shutdown, CPU pinning, and stats reporting.   │
│                                                                     │
│  ┌─────────────────────┐          ┌─────────────────────────────┐  │
│  │     UDPSocket        │          │        MMapLogger            │  │
│  │                      │          │                              │  │
│  │ - socket(SOCK_DGRAM) │─packets─▶│ - mmap()'d log file         │  │
│  │ - SO_RCVBUF (64MB)   │          │ - Direct memcpy into region │  │
│  │ - SO_TIMESTAMPING    │          │ - Page-aligned batching      │  │
│  │ - recvmsg()          │          │ - Async msync() flushes      │  │
│  │ - SO_BUSY_POLL       │          │                              │  │
│  └─────────────────────┘          └─────────────────────────────┘  │
│                                                                     │
└─────────────────────────────────────────────────────────────────────┘
         ▲                                        │
         │ UDP packets from network               │ Written to disk
         │                                        ▼
    ┌─────────┐                           ┌──────────────┐
    │   NIC   │                           │  Log File    │
    │ (eth0)  │                           │ (packets.log)│
    └─────────┘                           └──────────────┘
```

### Design Principles

1. **Zero-Copy Path**: Packets flow from kernel → user-space buffer → mmap'd file. No intermediate allocations or copies beyond the minimum required `recvmsg` kernel→userspace copy.
2. **No Heap Allocations in Hot Path**: The receive buffer is stack-allocated (cache-line aligned). The log file is pre-allocated via `mmap`.
3. **Batched I/O**: Writes accumulate in the mmap region. `msync(MS_ASYNC)` is called only when a full 4KB page has been filled.
4. **CPU Affinity**: The capture thread can be pinned to a dedicated core to avoid scheduler jitter.
5. **Kernel Timestamps**: `SO_TIMESTAMPING` provides nanosecond-resolution packet arrival times from the kernel, more accurate than user-space `clock_gettime`.

---

## End-to-End Data Flow

```
 Network Wire
      │
      ▼
 ┌─────────┐
 │   NIC   │  DMA's packet into kernel ring buffer
 └────┬────┘
      │ interrupt / NAPI poll
      ▼
 ┌──────────────────┐
 │  Kernel Socket   │  Stores packet in SO_RCVBUF (64MB)
 │  Receive Buffer  │  Stamps with SO_TIMESTAMPING
 └────────┬─────────┘
          │ recvmsg() syscall
          ▼
 ┌──────────────────────────────────────┐
 │  User-Space Receive Buffer           │
 │  (stack-allocated, 64-byte aligned)  │
 │  65535 bytes on stack                │
 └────────┬─────────────────────────────┘
          │ memcpy (header + payload)
          ▼
 ┌──────────────────────────────────────┐
 │  MMap'd Log File Region              │
 │  (pre-faulted with MAP_POPULATE)     │
 │                                      │
 │  ┌────────────┬──────────────────┐   │
 │  │ PktHeader  │   Payload Data   │   │ ← Packet N
 │  ├────────────┼──────────────────┤   │
 │  │ PktHeader  │   Payload Data   │   │ ← Packet N+1
 │  ├────────────┼──────────────────┤   │
 │  │    ...     │       ...        │   │
 │  └────────────┴──────────────────┘   │
 │                                      │
 │  When write_offset crosses 4KB       │
 │  boundary → msync(MS_ASYNC)          │
 └──────────────────────────────────────┘
          │ kernel writeback (async)
          ▼
 ┌──────────────────┐
 │    Disk / SSD    │
 └──────────────────┘
```

### Step-by-Step Flow:

1. **Packet arrives on NIC** → DMA'd into kernel socket buffer
2. **Kernel stamps the packet** with `SO_TIMESTAMPING` nanosecond timestamp
3. **`recvmsg()` copies** packet data + ancillary timestamp into user-space stack buffer
4. **PacketCapture fills `PacketHeader`** with timestamp, sequence number, source IP/port
5. **`MMapLogger::write_packet()` does two `memcpy`s** into the pre-mapped file region:
   - First: 32-byte `PacketHeader`
   - Second: Variable-length payload
6. **Every 4KB of writes**, `msync(MS_ASYNC)` is called to schedule disk writeback without blocking
7. **On shutdown**, `msync(MS_SYNC)` ensures all data reaches disk, then the file is truncated to actual bytes written

---

## Component Deep Dive

### `common.h` — Shared Types and Constants

| Item | Purpose |
|------|---------|
| `PacketHeader` | 32-byte cache-aligned struct: timestamp, lengths, sequence, source info |
| `MAX_PACKET_SIZE` | 65535 bytes (max UDP payload) |
| `PAGE_SIZE` | 4096 bytes (Linux page size for msync alignment) |
| `DEFAULT_RCVBUF_SIZE` | 64MB socket buffer |
| `DEFAULT_LOG_FILE_SIZE` | 1GB mmap region |
| `FLUSH_THRESHOLD` | 4KB — triggers async flush |

### `UDPSocket` — Network I/O Layer

**Responsibilities:**
- Creates and configures a UDP socket for high-throughput capture
- Sets `SO_RCVBUF` / `SO_RCVBUFFORCE` to 64MB to absorb bursts
- Enables `SO_TIMESTAMPING` for kernel-level nanosecond timestamps
- Optionally enables `SO_BUSY_POLL` to spin-wait for packets (reduces latency)
- Uses `recvmsg()` to receive packets with scatter/gather I/O and ancillary data

**Key Design Decisions:**
- `recvmsg()` over `recv()`/`recvfrom()`: needed to access ancillary data (timestamps) via control messages (`cmsg`)
- Fallback chain: `SO_TIMESTAMPING` → `SO_TIMESTAMP` → `clock_gettime()` ensures timestamps always available
- `SO_RCVBUFFORCE` attempted first (requires `CAP_NET_ADMIN`) before falling back to `SO_RCVBUF`

### `MMapLogger` — Zero-Copy Disk Writer

**Responsibilities:**
- Creates/truncates a log file to the desired size
- Maps it into process memory with `MAP_SHARED | MAP_POPULATE`
- Provides `write_packet()` that memcpy's directly into the mapped region
- Tracks write offset and flushes to disk in page-aligned chunks
- On destruction: syncs remaining data and truncates file to actual size

**Key Design Decisions:**
- `MAP_POPULATE`: pre-faults all pages at startup to avoid page faults during capture (trades startup time for runtime determinism)
- `MADV_SEQUENTIAL`: tells the kernel we're writing linearly, enabling read-ahead and efficient page cache management
- `MS_ASYNC` for batched flushes: non-blocking, just marks pages dirty for the kernel's writeback thread
- File truncated on close: the pre-allocated file can be huge (1GB+), but only actual data persists

### `PacketCapture` — The Engine

**Responsibilities:**
- Owns `UDPSocket` and `MMapLogger` instances
- Runs the main capture loop (tight, no allocations)
- Handles `SIGINT`/`SIGTERM` for graceful shutdown
- Pins the capture thread to a CPU core (optional)
- Tracks and reports capture statistics

**Key Design Decisions:**
- `alignas(64)` stack buffer: ensures the receive buffer doesn't cross cache lines, reducing store-to-load forwarding stalls
- Atomic stats counters: allow reading stats from another context without locks
- Signal-safe shutdown: uses `sig_atomic_t`-compatible `std::atomic<bool>` checked in the loop
- Statistics checked by time delta, not every iteration (avoids `clock_gettime` per packet)

---

## Building the Project

### Prerequisites

- Linux (tested on Ubuntu 20.04+, kernel 4.14+)
- GCC 10+ or Clang 12+ (C++20 required)
- CMake 3.16+

### Build Commands

```bash
# From the project root directory
cd project1-udp-packet-logger

# Create build directory
mkdir -p build && cd build

# Configure (Release for performance, Debug for development)
cmake -DCMAKE_BUILD_TYPE=Release ..

# Build
make -j$(nproc)

# Binaries produced:
#   build/udp_logger      — The packet capture application
#   build/udp_generator   — Test traffic generator
```

### Build Variants

```bash
# Debug build (with symbols, no optimization)
cmake -DCMAKE_BUILD_TYPE=Debug ..

# Release build (O3, LTO, march=native)
cmake -DCMAKE_BUILD_TYPE=Release ..

# With AddressSanitizer (for development)
cmake -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS="-fsanitize=address" ..
```

---

## Running the Logger

### Basic Usage

```bash
# Terminal 1: Start the logger
./udp_logger -p 9000 -o capture.log -s 512

# Terminal 2: Send test traffic
./udp_generator -p 9000 -r 100000 -s 256
```

### Command-Line Options (Logger)

| Flag | Long | Description | Default |
|------|------|-------------|---------|
| `-a` | `--address` | Bind IP address | `0.0.0.0` |
| `-p` | `--port` | UDP port | `9000` |
| `-o` | `--output` | Log file path | `packets.log` |
| `-s` | `--size` | Log file size (MB) | `1024` |
| `-c` | `--cpu` | Pin to CPU core | disabled |
| `-b` | `--busy-poll` | Busy poll timeout (μs) | disabled |
| `-r` | `--rcvbuf` | Receive buffer (MB) | `64` |
| `-q` | `--quiet` | Suppress stats | off |

### Command-Line Options (Generator)

| Flag | Long | Description | Default |
|------|------|-------------|---------|
| `-t` | `--target` | Destination IP | `127.0.0.1` |
| `-p` | `--port` | Destination port | `9000` |
| `-s` | `--size` | Packet size (bytes) | `512` |
| `-r` | `--rate` | Packets per second | `100000` |
| `-n` | `--count` | Total packets (0=∞) | `0` |

### Increasing Socket Buffer (System Tuning)

```bash
# Check current max
cat /proc/sys/net/core/rmem_max

# Increase to 128MB (requires root)
sudo sysctl -w net.core.rmem_max=134217728
sudo sysctl -w net.core.rmem_default=134217728
```

---

## Building From Scratch Guide

This section describes how to build this project incrementally if you were implementing it yourself. Each phase builds upon the previous one.

### Phase 1: The MMapLogger (Start Here)

**Why first:** This is the most self-contained component. It teaches `mmap`, file I/O, and memory management without requiring networking.

**Steps:**
1. Create `common.h` with the `PacketHeader` struct and constants
2. Implement `MMapLogger` class:
   - Start with just `open()` + `ftruncate()` + `mmap()`
   - Add `write_packet()` that does a simple `memcpy`
   - Add `flush_async()` / `flush_sync()` with `msync()`
3. Write a simple test `main()` that creates a logger and writes fake packets

**Test it:**
```cpp
// Quick standalone test
MMapLogger logger("test.log", 1024 * 1024); // 1MB
PacketHeader hdr{};
hdr.timestamp_ns = 12345;
hdr.packet_len = 10;
uint8_t data[10] = {1,2,3,4,5,6,7,8,9,10};
logger.write_packet(hdr, data, 10);
// hexdump -C test.log | head
```

**Concepts learned:**
- `mmap()` with `MAP_SHARED` vs `MAP_PRIVATE`
- `MAP_POPULATE` for pre-faulting
- `madvise()` access patterns
- `msync()` for durability guarantees
- File descriptor lifecycle management

---

### Phase 2: The UDPSocket

**Why second:** Introduces socket programming and `recvmsg()`. You can test it independently with `netcat`.

**Steps:**
1. Create basic UDP socket with `socket()` + `bind()`
2. Add `SO_RCVBUF` configuration
3. Implement `receive_packet()` using `recvmsg()`:
   - First, just get it working with a simple `recv()`
   - Then migrate to `recvmsg()` with `struct msghdr`
   - Then add `cmsg` parsing for timestamps
4. Enable `SO_TIMESTAMPING` and extract kernel timestamps

**Test it:**
```bash
# In one terminal, run your socket test program
./socket_test  # prints received packets and timestamps

# In another terminal
echo "hello" | nc -u 127.0.0.1 9000
```

**Concepts learned:**
- `struct msghdr` and scatter/gather I/O (`iovec`)
- Control messages (`cmsg`) and ancillary data
- `SO_TIMESTAMPING` vs `SO_TIMESTAMP` (ns vs μs)
- `SO_RCVBUF` / `SO_RCVBUFFORCE` and kernel buffer management
- `SO_BUSY_POLL` for latency reduction

---

### Phase 3: Connect Socket → Logger

**Why third:** Now you combine the two components. This is the "aha" moment where you see zero-copy in action.

**Steps:**
1. Create a simple loop: `receive_packet()` → `write_packet()`
2. Verify data flows from network to disk without intermediate buffers
3. Add the `PacketHeader` population (sequence numbers, timestamps)
4. Test with the traffic generator (or `nc` for simple tests)

**Test it:**
```bash
# Run logger
./udp_logger -p 9000 -o test.log -s 10

# Send packets
./udp_generator -p 9000 -r 1000 -n 100

# Verify
hexdump -C test.log | head -50
```

---

### Phase 4: The PacketCapture Engine (Polish)

**Why last:** This wraps everything in a production-ready engine with proper lifecycle management.

**Steps:**
1. Add signal handling (`SIGINT`/`SIGTERM`) for graceful shutdown
2. Add CPU pinning with `pthread_setaffinity_np()`
3. Add statistics tracking (packets/sec, bytes, drop rate)
4. Add command-line argument parsing
5. Add periodic stats reporting

**Concepts learned:**
- Signal-safe programming (`sig_atomic_t`, async-signal-safe functions)
- CPU affinity and scheduler interaction
- `std::atomic` for lock-free statistics
- Argument parsing with `getopt_long`

---

### Phase 5: The Traffic Generator

**Why separate:** A proper test tool lets you stress-test and benchmark.

**Steps:**
1. Basic `sendto()` loop
2. Add rate limiting with `nanosleep()`
3. Add configurable packet size and content
4. Add reporting (actual rate vs target rate)

---

### Phase 6: Performance Optimization

After the functional implementation works:

1. **Profile with `perf`:**
   ```bash
   perf record -g ./udp_logger -p 9000 -o /dev/shm/perf_test.log -s 100
   # (send traffic in another terminal)
   perf report
   ```

2. **Check for page faults:**
   ```bash
   perf stat -e page-faults ./udp_logger ...
   ```

3. **Monitor drops:**
   ```bash
   watch -n1 'cat /proc/net/udp | grep 2328'  # 2328 = 0x918 = port 9000 hex... check column
   # Or:
   ss -u -a | grep 9000
   ```

4. **Tune incrementally:**
   - Increase `SO_RCVBUF` if drops occur
   - Enable `SO_BUSY_POLL` for lower latency
   - Pin to an isolated CPU core (`isolcpus=` kernel param)
   - Use hugepages for the mmap region (advanced)

---

## Performance Tuning

### System Configuration

```bash
# 1. Increase socket buffer limits
sudo sysctl -w net.core.rmem_max=134217728
sudo sysctl -w net.core.rmem_default=67108864

# 2. Enable busy polling globally
sudo sysctl -w net.core.busy_read=50
sudo sysctl -w net.core.busy_poll=50

# 3. Disable irqbalance (pin NIC interrupts manually)
sudo systemctl stop irqbalance

# 4. Pin NIC interrupts to specific CPU
# Find IRQ number for your NIC
cat /proc/interrupts | grep eth0
# Set affinity (e.g., CPU 2)
echo 4 > /proc/irq/<IRQ_NUM>/smp_affinity  # bitmask: CPU 2 = 0x4

# 5. Use isolated CPUs
# Add to kernel command line: isolcpus=2,3
# Then pin logger to CPU 2: ./udp_logger -c 2
```

### Performance Expectations

| Metric | Target | How to Verify |
|--------|--------|---------------|
| Throughput | 10 Gbps sustained | `udp_generator` at max rate |
| CPU usage | <10% at 1M pps | `top` or `perf stat` |
| Packet drops | 0 | `ss -u -a` or `/proc/net/udp` |
| Write latency | <1μs per packet | `perf` annotate on `write_packet` |

---

## Testing and Verification

### Functional Test

```bash
# 1. Start logger (small file for quick test)
./udp_logger -p 9000 -o test.log -s 10

# 2. Send known data
./udp_generator -p 9000 -r 1000 -n 1000 -s 64

# 3. Verify packet count
# Each packet = 32 (header) + 64 (payload) = 96 bytes
# 1000 packets × 96 bytes = 96000 bytes
ls -la test.log  # Should be 96000 bytes

# 4. Verify with hexdump
hexdump -C test.log | head
```

### Stress Test

```bash
# Send at maximum rate
./udp_generator -p 9000 -r 0 -s 1024  # rate=0 means no delay

# Monitor drops in another terminal
watch -n1 'ss -u -a | grep 9000'
```

### Compare with tcpdump

```bash
# Capture with tcpdump simultaneously
sudo tcpdump -i lo udp port 9000 -c 1000 -w tcpdump_capture.pcap &

# Send traffic
./udp_generator -p 9000 -r 10000 -n 1000

# Compare packet counts
tcpdump -r tcpdump_capture.pcap | wc -l  # Should match logger's count
```

---

## Log File Format

The log file is a flat binary file with sequential packet records:

```
┌──────────────────────────────────────────┐
│ Offset 0:                                │
│   PacketHeader (32 bytes)                │
│     - timestamp_ns:  uint64 (8 bytes)    │
│     - packet_len:    uint32 (4 bytes)    │
│     - capture_len:   uint32 (4 bytes)    │
│     - sequence_num:  uint64 (8 bytes)    │
│     - src_ip:        uint32 (4 bytes)    │
│     - src_port:      uint16 (2 bytes)    │
│     - _padding:      uint16 (2 bytes)    │
│   Payload (packet_len bytes)             │
├──────────────────────────────────────────┤
│ Offset 32 + packet_len:                  │
│   PacketHeader (32 bytes)                │
│   Payload (packet_len bytes)             │
├──────────────────────────────────────────┤
│ ... repeating ...                        │
└──────────────────────────────────────────┘
```

### Reading the Log (Python Example)

```python
import struct
import socket

HEADER_FORMAT = '<QIIQIHh'  # little-endian
HEADER_SIZE = struct.calcsize(HEADER_FORMAT)  # 32 bytes

with open('packets.log', 'rb') as f:
    while True:
        hdr_data = f.read(HEADER_SIZE)
        if len(hdr_data) < HEADER_SIZE:
            break
        
        ts_ns, pkt_len, cap_len, seq, src_ip, src_port, _ = \
            struct.unpack(HEADER_FORMAT, hdr_data)
        
        payload = f.read(pkt_len)
        if len(payload) < pkt_len:
            break
        
        ip_str = socket.inet_ntoa(struct.pack('!I', src_ip))
        print(f"[{seq}] {ip_str}:{socket.ntohs(src_port)} "
              f"len={pkt_len} ts={ts_ns}ns")
```

---

## Project Structure

```
project1-udp-packet-logger/
├── CMakeLists.txt          # Build configuration
├── README.md               # This file
├── include/
│   ├── common.h            # Shared types, constants, PacketHeader
│   ├── mmap_logger.h       # MMapLogger interface
│   ├── udp_socket.h        # UDPSocket interface
│   └── packet_capture.h    # PacketCapture engine interface
├── src/
│   ├── main.cpp            # Entry point, CLI parsing
│   ├── mmap_logger.cpp     # MMapLogger implementation
│   ├── udp_socket.cpp      # UDPSocket implementation
│   └── packet_capture.cpp  # PacketCapture implementation
├── tools/
│   └── udp_generator.cpp   # Test traffic generator
└── docs/
    └── (additional docs)
```
