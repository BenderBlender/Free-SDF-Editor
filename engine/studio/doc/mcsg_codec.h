#pragma once

#include "scene_document.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace sdf_studio::doc {

struct CodecResult {
    bool ok = false;
    std::string error;
    SceneDocument doc;
};

// Парсит текстовый документ в формате MagicaCSG (.mcsg v2/v730: без корневых {}, без запятых, с // комментариями)
// или нативном формате .sdfdoc (UTF-8 JSON/JSONC).
CodecResult parse_mcsg_or_sdfdoc(std::string_view text);
CodecResult load_document_file(const std::filesystem::path& path);

// Сериализует SceneDocument в текстовый .mcsg с сохранением неизвестных полей и палитры (CRLF по стандарту MagicaCSG).
std::string serialize_mcsg(const SceneDocument& doc);
// Сериализует SceneDocument в нативный UTF-8 JSON (.sdfdoc) с сохранением всех метаданных и extra_fields.
std::string serialize_sdfdoc(const SceneDocument& doc);

bool save_document_file(const SceneDocument& doc, const std::filesystem::path& path,
                        bool as_sdfdoc = false, std::string* out_error = nullptr);

} // namespace sdf_studio::doc
