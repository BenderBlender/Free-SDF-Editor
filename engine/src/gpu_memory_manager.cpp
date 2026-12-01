#include "sdf_engine/gpu_memory_manager.h"

namespace sdf_engine {

GPUMemoryManager::GPUMemoryManager()
    : next_free_address_(0), gpu_hash_table_(nullptr), gpu_brick_pool_(nullptr) {
}

GPUMemoryManager::~GPUMemoryManager() {
    // TODO: release GPU resources
}

uint32_t GPUMemoryManager::alloc_brick(uint32_t x, uint32_t y, uint32_t z) {
    BrickKey key{x, y, z};
    auto it = brick_map_.find(key);
    if (it != brick_map_.end()) {
        return it->second; // Already allocated
    }
    uint32_t addr = next_free_address_++;
    brick_map_[key] = addr;
    return addr;
}

void GPUMemoryManager::free_brick(uint32_t x, uint32_t y, uint32_t z) {
    BrickKey key{x, y, z};
    brick_map_.erase(key);
    // TODO: reclaim address for reuse (free list)
}

uint32_t GPUMemoryManager::get_brick_address(uint32_t x, uint32_t y, uint32_t z) const {
    BrickKey key{x, y, z};
    auto it = brick_map_.find(key);
    return (it != brick_map_.end()) ? it->second : 0xFFFFFFFF;
}

void GPUMemoryManager::upload_hash_table() {
    // TODO: serialize brick_map_ to GPU buffer
}

} // namespace sdf_engine
