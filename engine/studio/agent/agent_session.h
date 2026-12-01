#pragma once

#include "../doc/document_compiler.h"
#include "../doc/scene_document.h"
#include "../doc/studio_history.h"
#include "../kitbash/kitbash_library.h"
#include "agent_json.h"
#include "engine.h"

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

namespace sdf_studio::agent {

class AgentSession {
public:
    AgentSession();
    ~AgentSession();

    void set_workspace_root(std::filesystem::path root);
    const std::filesystem::path& workspace_root() const noexcept { return workspace_root_; }

    JsonValue dispatch(const std::string& command, const JsonValue& args);
    void release_gpu();

private:
    struct OpenDocEntry {
        doc::SceneDocument doc{};
        doc::StudioHistory history{};
        doc::SelectionState sel{};
        std::filesystem::path path;
        std::filesystem::file_time_type disk_mtime{};
        bool has_mtime = false;
    };

    void ensure_kitbash_initialized();
    std::filesystem::path resolve_doc_path(const std::string& raw_path) const;
    std::filesystem::path resolve_output_path(const std::string& raw_path) const;
    bool get_or_load_doc(const std::string& raw_path, OpenDocEntry*& out_entry, std::string& out_err);
    bool commit_and_save_doc(OpenDocEntry& entry, const std::string& history_label, bool save_to_disk, std::string& out_err);
    void refresh_disk_mtime(OpenDocEntry& entry);
    sdf_engine::Engine& ensure_gpu_engine(uint32_t w, uint32_t h);

    // Command handlers
    JsonValue cmd_doc_create(const JsonValue& args);
    JsonValue cmd_doc_open_inspect(const JsonValue& args);
    JsonValue cmd_doc_save(const JsonValue& args);
    JsonValue cmd_doc_undo_redo(const JsonValue& args);
    JsonValue cmd_apply_ops(const JsonValue& args);
    JsonValue cmd_op_set_modifiers(const JsonValue& args);
    JsonValue cmd_op_set_contour(const JsonValue& args);
    JsonValue cmd_op_set_gear(const JsonValue& args);
    JsonValue cmd_tube_edit(const JsonValue& args);
    JsonValue cmd_kitbash_list(const JsonValue& args);
    JsonValue cmd_kitbash_insert(const JsonValue& args);
    JsonValue cmd_kitbash_save(const JsonValue& args);
    JsonValue cmd_material_set(const JsonValue& args);
    JsonValue cmd_surface_probe(const JsonValue& args);
    JsonValue cmd_qa(const JsonValue& args);
    JsonValue cmd_render(const JsonValue& args);
    JsonValue cmd_export_obj(const JsonValue& args);
    JsonValue cmd_hot_reload(const JsonValue& args);
    JsonValue cmd_worker_control(const JsonValue& args);

    std::filesystem::path workspace_root_;
    std::unordered_map<std::string, std::unique_ptr<OpenDocEntry>> docs_;
    bool kitbash_ready_ = false;
    kitbash::KitbashLibrary kitbash_;
    std::unique_ptr<sdf_engine::Engine> gpu_engine_;
    uint32_t gpu_w_ = 0u;
    uint32_t gpu_h_ = 0u;
    std::string gpu_doc_key_;
    std::string gpu_ibl_key_;
};

} // namespace sdf_studio::agent
