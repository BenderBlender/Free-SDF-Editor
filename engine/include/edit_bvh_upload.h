#pragma once

#include "edit_bvh.h"
#include <cstddef>

namespace sdf {
struct EditBVHLayout {
    uint32_t node_count, edit_count, indices_offset, bounds_offset, byte_size;
};

struct EditBVHCopy {
    size_t offset;
    std::vector<std::byte> bytes;
};

EditBVHLayout edit_bvh_layout(const EditBVH& tree);
std::vector<std::byte> pack_edit_bvh(const EditBVH& tree);
// После перестройки требуется полная загрузка. При refit передаётся путь из того же обновления.
std::vector<EditBVHCopy> edit_bvh_patches(const EditBVH& tree, uint32_t edit,
                                          std::span<const uint32_t> dirty_nodes);
}
