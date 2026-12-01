// brick_cache.h — CPU-side brick cache manager

#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

using Microsoft::WRL::ComPtr;

namespace sdf {

// Brick cache configuration (matches brick_cache.hlsli)
constexpr uint32_t BRICK_SIZE = 8;
constexpr uint32_t BRICK_VOXEL_COUNT = 512; // 8³
constexpr uint32_t HASH_TABLE_SIZE = 1048576; // 1M entries
constexpr uint32_t HASH_EMPTY_KEY = 0xFFFFFFFF;

struct BrickCacheConfig {
    uint32_t capacity; // Max number of bricks (e.g., 65536 = 256 MB at 4KB/brick)
    bool enable_lru;   // LRU eviction (vs. random)
};

// Hash table entry (matches HLSL struct)
struct HashEntry {
    uint32_t key;           // BrickKey.packed
    uint32_t brick_index;
    uint32_t lru_timestamp;
    uint32_t lock;
};

class BrickCache {
public:
    BrickCache(ID3D12Device* device, const BrickCacheConfig& config);
    ~BrickCache();

    // Initialize GPU resources
    bool initialize();

    // Clear cache (reset hash table)
    void clear(ID3D12GraphicsCommandList* cmd_list);

    // GPU resources for binding
    ID3D12Resource* get_hash_table_resource() const { return hash_table_.Get(); }
    ID3D12Resource* get_brick_data_resource() const { return brick_data_.Get(); }
    ID3D12Resource* get_lru_counter_resource() const { return lru_counter_.Get(); }

    // UAV descriptors (created by caller)
    D3D12_UNORDERED_ACCESS_VIEW_DESC get_hash_table_uav_desc() const;
    D3D12_UNORDERED_ACCESS_VIEW_DESC get_brick_data_uav_desc() const;

    uint32_t get_capacity() const { return config_.capacity; }

private:
    ID3D12Device* device_;
    BrickCacheConfig config_;

    ComPtr<ID3D12Resource> hash_table_;     // StructuredBuffer<HashEntry>
    ComPtr<ID3D12Resource> brick_data_;     // StructuredBuffer<float>
    ComPtr<ID3D12Resource> lru_counter_;    // ByteAddressBuffer (single uint)
};

} // namespace sdf
