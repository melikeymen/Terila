#pragma once

// Runtime tuning for the connection layer. The config file fills these once at startup,
// before any connection is accepted, so every connection reads the same values.

#include <cstddef>

namespace terila::network {

    struct NetworkConfig {
        // Largest packet accumulator a peer may build before the connection closes.
        std::size_t max_read_bytes = 4 * 1024 * 1024;
        // Chunks handed to the workers at once for one streaming player.
        std::size_t chunks_per_batch = 8;
        // Framed chunk packets share one write until the group reaches this size.
        std::size_t chunk_group_bytes = 64 * 1024;
        // Packets the socket takes per gathered write.
        std::size_t max_write_queue = 8;
        // Retired write buffers kept for reuse.
        std::size_t max_write_pool = 64;
        // Chunk saves a player may queue before the connection waits.
        std::size_t max_pending_saves = 512;
    };

    inline NetworkConfig& network_config() noexcept {
        static NetworkConfig config;
        return config;
    }

} // namespace terila::network
