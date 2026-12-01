#include "kitbash_library.h"

#include "../studio_host.h"

#include <filesystem>
#include <vector>

namespace sdf_studio::kitbash {

uint32_t KitbashLibrary::tick_thumbnails(StudioHost& host, uint32_t max_per_tick) {
    uint32_t rendered_this_tick = 0u;
    for (size_t i = 0; i < assets_.size(); ++i) {
        auto& a = assets_[i];
        if (a.thumb_ready || a.thumb_failed) continue;
        if (a.thumb_slot >= 1024u) {
            a.thumb_failed = true;
            continue;
        }
        if (!host.acquire_kitbash_thumb_slot(a.thumb_slot, &a.thumb_tex, &a.thumb_uv)) {
            a.thumb_failed = true;
            continue;
        }
        const std::filesystem::path cpath = thumb_cache_path(a);
        std::error_code ec;
        if (std::filesystem::exists(cpath, ec)) {
            uint32_t w = 0u, h = 0u;
            std::vector<uint8_t> rgba;
            if (StudioHost::load_png_rgba(cpath, w, h, rgba) && w >= 16u && h >= 16u) {
                if (host.upload_kitbash_thumb_rgba(a.thumb_slot, w, h, rgba.data())) {
                    a.thumb_ready = true;
                    continue;
                }
            }
        }
        if (rendered_this_tick >= max_per_tick) {
            continue;
        }
        const auto compiled = doc::compile_document(a.asset_doc);
        if (!compiled.has_bounds || compiled.world_edits.empty()) {
            a.thumb_failed = true;
            continue;
        }
        std::vector<uint8_t> rgba;
        if (host.render_scene_thumbnail_rgba(compiled.as_engine_input(), compiled.bounds_min, compiled.bounds_max, rgba)) {
            host.upload_kitbash_thumb_rgba(a.thumb_slot, 128u, 128u, rgba.data());
            StudioHost::save_png_rgba(cpath, 128u, 128u, rgba);
            a.thumb_ready = true;
            ++rendered_this_tick;
        } else {
            a.thumb_failed = true;
        }
    }
    return rendered_this_tick;
}

void KitbashLibrary::ensure_all_thumbnails(StudioHost& host) {
    tick_thumbnails(host, static_cast<uint32_t>(assets_.size() + 1u));
}

} // namespace sdf_studio::kitbash
