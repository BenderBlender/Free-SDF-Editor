#pragma once

#include "../doc/scene_document.h"
#include "../doc/document_compiler.h"
#include "../doc/studio_history.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace sdf_studio {
class StudioHost;
}

namespace sdf_studio::kitbash {

struct KitbashFolderNode {
    std::string name;
    std::string full_path;
    std::vector<KitbashFolderNode> subfolders;
    std::vector<size_t> asset_indices;
};

struct KitbashAsset {
    doc::KitbashMeta meta{};
    std::filesystem::path file_path; // empty for compiled-in built-in assets
    doc::SceneDocument asset_doc{};
    bool doc_loaded = false;
    uint64_t content_hash = 0ull;

    // GPU Thumbnail Atlas state (uint64_t matches ImTextureID = ImU64 without pulling ImGui headers)
    uint32_t thumb_slot = UINT32_MAX;
    uint64_t thumb_tex = 0;
    std::array<float, 4> thumb_uv{0.0f, 0.0f, 1.0f, 1.0f};
    bool thumb_ready = false;
    bool thumb_failed = false;
};

struct KitbashInsertParams {
    bool as_new_object = true;
    bool scale_is_target_mm = false;
    float scale_value = 1.0f;
    bool bake_scale = true;
    bool has_surface_hit = false;
    std::array<float, 3> world_pos_yup{0.0f, 0.0f, 0.0f};
    std::array<float, 3> world_normal_yup{0.0f, 1.0f, 0.0f};
    uint32_t target_object_id = 0u;
    uint32_t after_op_id = 0u;
};

class KitbashLibrary {
public:
    void initialize(std::filesystem::path user_root = "assets/kitbash_user",
                    std::filesystem::path thumb_cache_dir = ".work/kitbash_cache");

    void refresh_user_assets();

    const std::vector<KitbashAsset>& assets() const noexcept { return assets_; }
    const KitbashFolderNode& root_folder() const noexcept { return root_folder_; }

    const KitbashAsset* find_by_id(const std::string& id) const noexcept;
    int find_index_by_id(const std::string& id) const noexcept;

    // Lazy thumbnail pump (renders max_per_tick un-cached items on GPU + saves PNG cache)
    uint32_t tick_thumbnails(StudioHost& host, uint32_t max_per_tick = 2u);
    void ensure_all_thumbnails(StudioHost& host);

    bool insert_asset(size_t asset_idx,
                      doc::SceneDocument& dst_doc,
                      const KitbashInsertParams& params,
                      uint32_t* out_object_id = nullptr,
                      uint32_t* out_op_id = nullptr,
                      std::string* out_error = nullptr) const;

    bool save_selection_as_asset(const doc::SceneDocument& src_doc,
                                 const doc::SelectionState& sel,
                                 bool single_op_mode,
                                 doc::KitbashMeta meta,
                                 std::string* out_saved_id = nullptr,
                                 std::string* out_error = nullptr);

    bool rename_user_asset(const std::string& id,
                           const std::string& new_name,
                           std::string* out_error = nullptr);

    bool delete_user_asset(const std::string& id, std::string* out_error = nullptr);

    const std::filesystem::path& user_root() const noexcept { return user_root_; }
    const std::filesystem::path& cache_dir() const noexcept { return cache_dir_; }

private:
    std::filesystem::path user_root_{"assets/kitbash_user"};
    std::filesystem::path cache_dir_{".work/kitbash_cache"};
    std::vector<KitbashAsset> assets_;
    KitbashFolderNode root_folder_{"Root", "", {}, {}};

    void rebuild_folder_tree();
    std::filesystem::path thumb_cache_path(const KitbashAsset& a) const;
};

void build_builtin_kitbash_assets(std::vector<KitbashAsset>& out_assets);

} // namespace sdf_studio::kitbash
