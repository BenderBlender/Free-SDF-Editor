#pragma once

#include "scene_document.h"
#include "studio_history.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sdf_studio::doc {

struct ClipboardPayload {
    enum class Kind : uint8_t { None = 0, Objects = 1, CsgOps = 2 };

    Kind kind = Kind::None;
    uint32_t source_object_id = 0;
    uint32_t source_group_id = 0;
    TransformTrs source_obj_transform{};
    std::vector<ObjectNode> objects;
    std::vector<GroupDef> referenced_groups;
    std::vector<CsgOpNode> ops;
    bool was_cut = false;
    uint32_t paste_repeat_count = 0;

    bool valid() const noexcept {
        if (kind == Kind::Objects) return !objects.empty();
        if (kind == Kind::CsgOps) return !ops.empty();
        return false;
    }
};

// Преобразование TransformTrs <-> column-major 4x4 (оси столбцов как в .mcsg)
std::array<float, 16> transform_trs_to_mat4(const TransformTrs& tr) noexcept;
TransformTrs mat4_to_transform_trs(const std::array<float, 16>& m) noexcept;

// Пересчёт локального трансформа операции A -> B с сохранением мировой позы документа
void remap_op_tree_transform(const TransformTrs& src_obj_tr,
                             const TransformTrs& dst_obj_tr,
                             CsgOpNode& op) noexcept;

class StudioClipboard {
public:
    void set_use_os_clipboard(bool enabled) noexcept { use_os_clipboard_ = enabled; }
    bool use_os_clipboard() const noexcept { return use_os_clipboard_; }

    void clear() noexcept;
    bool has_payload() const noexcept { return payload_.valid(); }
    const ClipboardPayload& payload() const noexcept { return payload_; }
    const std::string& last_serialized() const noexcept { return last_serialized_; }

    bool copy_object(const SceneDocument& doc, uint32_t object_id, bool is_cut = false);
    bool copy_objects(const SceneDocument& doc, const std::vector<uint32_t>& object_ids, bool is_cut = false);
    bool copy_op(const SceneDocument& doc, uint32_t object_id, uint32_t op_id, bool is_cut = false);
    bool copy_ops(const SceneDocument& doc, uint32_t object_id, const std::vector<uint32_t>& op_ids, bool is_cut = false);

    bool paste_into(SceneDocument& doc,
                    SelectionState& sel,
                    bool as_instance = false,
                    bool preserve_local = false,
                    std::string* out_status = nullptr);

    // Прямая проверка/вставка из внешней строки буфера (в т.ч. для негативных тестов мусорных строк)
    bool paste_from_text(std::string_view clip_text,
                         SceneDocument& doc,
                         SelectionState& sel,
                         bool as_instance = false,
                         bool preserve_local = false,
                         std::string* out_status = nullptr);

    static std::string serialize_payload(const ClipboardPayload& p);
    static bool deserialize_payload(std::string_view text, ClipboardPayload& out_payload, std::string* out_error = nullptr);

private:
    bool apply_payload_paste(ClipboardPayload& active,
                             SceneDocument& doc,
                             SelectionState& sel,
                             bool as_instance,
                             bool preserve_local,
                             std::string* out_status);

    ClipboardPayload payload_{};
    std::string last_serialized_;
    bool use_os_clipboard_ = true;
};

// Платформенный Win32 буфер обмена (UTF-8 <-> CF_UNICODETEXT)
bool write_os_clipboard_text(std::string_view utf8_text);
bool read_os_clipboard_text(std::string& out_utf8_text);

} // namespace sdf_studio::doc
