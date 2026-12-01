#pragma once

#include "oracle_scene.h"
#include "sdf_types.h"

#include <span>
#include <vector>

// Сохраняет порядок стека S2. Неизвестная форма или операция и некорректный размер дают invalid_argument.
std::vector<sdf_engine::Edit> native_oracle_edits(std::span<const OracleEdit> edits);
