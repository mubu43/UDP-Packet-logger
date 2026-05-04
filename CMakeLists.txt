cmake_minimum_required(VERSION 3.16)
project(ZeroCopyUDPLogger VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Compiler flags for high-performance
add_compile_options(
    -Wall -Wextra -Wpedantic
    -march=native
    -O2
)

# Release-specific flags
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -march=native -flto")

# --- Main Logger Application ---
add_executable(udp_logger
    src/main.cpp
    src/udp_socket.cpp
    src/mmap_logger.cpp
    src/packet_capture.cpp
)

target_include_directories(udp_logger PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(udp_logger PRIVATE pthread)

# --- UDP Traffic Generator (Testing Tool) ---
add_executable(udp_generator
    tools/udp_generator.cpp
)

target_include_directories(udp_generator PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(udp_generator PRIVATE pthread)
