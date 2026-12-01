#pragma once
#include <cstdint>
#include <vector>

namespace sdf_engine {

// Octree node: 8 child pointers (16-bit indices into atlas)
struct OctNode {
    uint16_t children[8]; // 0xFFFF = leaf/empty
};

// Octree atlas: flat array of nodes, GPU-friendly
class OctreeAtlas {
public:
    OctreeAtlas();
    ~OctreeAtlas();

    // Allocate a new node, returns index
    uint16_t alloc_node();

    // Get node by index
    OctNode& get_node(uint16_t idx);
    const OctNode& get_node(uint16_t idx) const;

    // Upload to GPU (called before render)
    void upload_to_gpu();

    // GPU buffer accessor
    void* get_gpu_buffer() const { return gpu_buffer_; }
    size_t get_node_count() const { return nodes_.size(); }

private:
    std::vector<OctNode> nodes_;
    void* gpu_buffer_; // ID3D12Resource*, opaque for now
};

} // namespace sdf_engine
