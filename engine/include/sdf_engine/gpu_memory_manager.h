#pragma once
#include <cstdint>
#include <unordered_map>

namespace sdf_engine {

// GPU memory manager: hash table mapping brick coords to GPU addresses
class GPUMemoryManager {
public:
    GPUMemoryManager();
    ~GPUMemoryManager();

    // Allocate GPU memory for a brick (8x8x8 voxels)
    // Returns GPU address (offset into brick pool)
    uint32_t alloc_brick(uint32_t x, uint32_t y, uint32_t z);

    // Free a brick
    void free_brick(uint32_t x, uint32_t y, uint32_t z);

    // Get GPU address for a brick (0xFFFFFFFF if not allocated)
    uint32_t get_brick_address(uint32_t x, uint32_t y, uint32_t z) const;

    // Upload hash table to GPU
    void upload_hash_table();

    void* get_gpu_hash_table() const { return gpu_hash_table_; }
    void* get_gpu_brick_pool() const { return gpu_brick_pool_; }

private:
    struct BrickKey {
        uint32_t x, y, z;
        bool operator==(const BrickKey& o) const { return x == o.x && y == o.y && z == o.z; }
    };

    struct BrickKeyHash {
        size_t operator()(const BrickKey& k) const {
            return ((size_t)k.x << 42) ^ ((size_t)k.y << 21) ^ (size_t)k.z;
        }
    };

    std::unordered_map<BrickKey, uint32_t, BrickKeyHash> brick_map_;
    uint32_t next_free_address_;

    void* gpu_hash_table_;  // ID3D12Resource*
    void* gpu_brick_pool_;  // ID3D12Resource*
};

} // namespace sdf_engine
