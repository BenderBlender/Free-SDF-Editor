// brick_cache.h — CPU-side brick cache manager (S2)

#pragma once

#include <cstdint>
#include <memory>

struct ID3D12Device;
struct ID3D12DescriptorHeap;

namespace sdf_engine {

class BrickCache {
public:
    BrickCache();
    ~BrickCache();

    // Initialize with max_bricks capacity and num_levels pyramid levels
    bool init(ID3D12Device* device, uint32_t max_bricks, uint32_t num_levels);

    // Get UAV descriptor heap (contains hash_table, brick_data, lru_counter at offsets 0-2)
    ID3D12DescriptorHeap* get_uav_heap() const;

    void shutdown();

private:
    struct BrickCacheImpl;
    std::unique_ptr<BrickCacheImpl> impl_;
};

} // namespace sdf_engine
