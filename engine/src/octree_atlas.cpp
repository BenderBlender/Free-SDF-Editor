#include "sdf_engine/octree_atlas.h"
#include <algorithm>

namespace sdf_engine {

OctreeAtlas::OctreeAtlas() : gpu_buffer_(nullptr) {
    // Reserve some space for the atlas
    nodes_.reserve(4096);
    // Node 0 is always the root (preallocate)
    OctNode root{};
    std::fill(std::begin(root.children), std::end(root.children), uint16_t(0xFFFF));
    nodes_.push_back(root);
}

OctreeAtlas::~OctreeAtlas() {
    // TODO: release gpu_buffer_ (ID3D12Resource)
}

uint16_t OctreeAtlas::alloc_node() {
    if (nodes_.size() >= 0xFFFF) {
        // Atlas full (16-bit index limit)
        return 0xFFFF;
    }
    OctNode node{};
    std::fill(std::begin(node.children), std::end(node.children), uint16_t(0xFFFF));
    nodes_.push_back(node);
    return static_cast<uint16_t>(nodes_.size() - 1);
}

OctNode& OctreeAtlas::get_node(uint16_t idx) {
    return nodes_[idx];
}

const OctNode& OctreeAtlas::get_node(uint16_t idx) const {
    return nodes_[idx];
}

void OctreeAtlas::upload_to_gpu() {
    // TODO: create/update ID3D12Resource with nodes_ data
    // For now, stub
}

} // namespace sdf_engine
