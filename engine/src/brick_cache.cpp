// brick_cache.cpp — CPU-side brick cache manager (S2)

#include "sdf_engine/brick_cache.h"
#include <d3d12.h>
#include <cstdio>

namespace sdf_engine {

struct BrickCache::BrickCacheImpl {
    ID3D12Device* device = nullptr;
    ID3D12DescriptorHeap* uav_heap = nullptr;
    ID3D12Resource* hash_table_buffer = nullptr;
    ID3D12Resource* brick_data_buffer = nullptr;
    ID3D12Resource* lru_counter_buffer = nullptr;

    uint32_t max_bricks = 0;
    uint32_t num_levels = 0;
};

BrickCache::BrickCache() : impl_(new BrickCacheImpl()) {}
BrickCache::~BrickCache() = default;

bool BrickCache::init(ID3D12Device* device, uint32_t max_bricks, uint32_t num_levels) {
    impl_->device = device;
    impl_->max_bricks = max_bricks;
    impl_->num_levels = num_levels;

    HRESULT hr;

    // Hash table size (next power of 2 >= max_bricks * 1.5)
    uint32_t hash_table_size = 1;
    while (hash_table_size < max_bricks * 3 / 2) {
        hash_table_size <<= 1;
    }

    // Create UAV descriptor heap (3 descriptors: hash_table, brick_data, lru_counter)
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 3;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&impl_->uav_heap));
    if (FAILED(hr)) {
        printf("[BrickCache] Failed to create UAV heap: 0x%08X\n", hr);
        return false;
    }

    // Create hash table buffer (RWStructuredBuffer<HashEntry>)
    // HashEntry = { uint key, uint brick_index, uint lru_timestamp } = 12 bytes
    D3D12_HEAP_PROPERTIES heap_props = {};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC buffer_desc = {};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = hash_table_size * 12; // 12 bytes per HashEntry
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.Format = DXGI_FORMAT_UNKNOWN;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buffer_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    hr = device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                         D3D12_RESOURCE_STATE_COMMON, nullptr,
                                         IID_PPV_ARGS(&impl_->hash_table_buffer));
    if (FAILED(hr)) {
        printf("[BrickCache] Failed to create hash table buffer: 0x%08X\n", hr);
        return false;
    }

    // Create brick data buffer (RWStructuredBuffer<float>)
    // Each brick = 8x8x8 = 512 floats = 2048 bytes
    buffer_desc.Width = static_cast<UINT64>(max_bricks) * 512 * sizeof(float);
    hr = device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                         D3D12_RESOURCE_STATE_COMMON, nullptr,
                                         IID_PPV_ARGS(&impl_->brick_data_buffer));
    if (FAILED(hr)) {
        printf("[BrickCache] Failed to create brick data buffer: 0x%08X\n", hr);
        return false;
    }

    // Create LRU counter buffer (RWByteAddressBuffer, 4 bytes)
    buffer_desc.Width = 4;
    buffer_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    hr = device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                         D3D12_RESOURCE_STATE_COMMON, nullptr,
                                         IID_PPV_ARGS(&impl_->lru_counter_buffer));
    if (FAILED(hr)) {
        printf("[BrickCache] Failed to create LRU counter buffer: 0x%08X\n", hr);
        return false;
    }

    // Create UAVs
    D3D12_CPU_DESCRIPTOR_HANDLE uav_handle = impl_->uav_heap->GetCPUDescriptorHandleForHeapStart();
    UINT descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // UAV 0: hash_table
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    uav_desc.Format = DXGI_FORMAT_UNKNOWN;
    uav_desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.FirstElement = 0;
    uav_desc.Buffer.NumElements = hash_table_size;
    uav_desc.Buffer.StructureByteStride = 12;
    device->CreateUnorderedAccessView(impl_->hash_table_buffer, nullptr, &uav_desc, uav_handle);

    // UAV 1: brick_data
    uav_handle.ptr += descriptor_size;
    uav_desc.Buffer.NumElements = max_bricks * 512;
    uav_desc.Buffer.StructureByteStride = sizeof(float);
    device->CreateUnorderedAccessView(impl_->brick_data_buffer, nullptr, &uav_desc, uav_handle);

    // UAV 2: lru_counter (RWByteAddressBuffer)
    uav_handle.ptr += descriptor_size;
    uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    uav_desc.Buffer.NumElements = 1;
    uav_desc.Buffer.StructureByteStride = 0;
    uav_desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device->CreateUnorderedAccessView(impl_->lru_counter_buffer, nullptr, &uav_desc, uav_handle);

    printf("[BrickCache] Initialized: %u max bricks, %u levels, %u hash table slots\n",
           max_bricks, num_levels, hash_table_size);
    return true;
}

ID3D12DescriptorHeap* BrickCache::get_uav_heap() const {
    return impl_->uav_heap;
}

void BrickCache::shutdown() {
    if (impl_->lru_counter_buffer) impl_->lru_counter_buffer->Release();
    if (impl_->brick_data_buffer) impl_->brick_data_buffer->Release();
    if (impl_->hash_table_buffer) impl_->hash_table_buffer->Release();
    if (impl_->uav_heap) impl_->uav_heap->Release();
}

} // namespace sdf_engine
