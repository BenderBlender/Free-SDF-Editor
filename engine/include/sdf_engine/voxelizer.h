// voxelizer.h — GPU voxelizer (S3)

#pragma once

#include <cstdint>
#include <memory>

struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12DescriptorHeap;

namespace sdf_engine {

struct float3 {
    float x, y, z;
};

struct BrickCacheResources {
    ID3D12DescriptorHeap* uav_heap; // Heap with hash_table, brick_data, lru_counter
};

class Voxelizer {
public:
    Voxelizer();
    ~Voxelizer();

    bool init(ID3D12Device* device);

    // Voxelize scene into brick cache at given pyramid level
    void voxelize(ID3D12GraphicsCommandList* cmd_list,
                  const BrickCacheResources& cache_resources,
                  const float3& volume_min,
                  const float3& volume_max,
                  uint32_t level);

    void shutdown();

private:
    struct VoxelizerImpl;
    std::unique_ptr<VoxelizerImpl> impl_;
};

} // namespace sdf_engine
