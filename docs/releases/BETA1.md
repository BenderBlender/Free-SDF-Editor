# Паспорт фиксации версии SDF-Studio Beta 1

- **Версия:** `Beta 1` (`0.1.0-beta.1`)
- **Дата фиксации:** `2026-12-01`
- **Запрос и задача Прораба:** `I-0055` / `P-041`
- **Ветка проекта до перехода на `Beta 2`:** `M:\Neyrosety\Conept-Art-3D-Modeler` (не использует Git; зафиксировано пофайловыми архивами и манифестом SHA-256)

## 1. Где лежат бэкапы Beta 1

1. **Полный архивный бэкап (на `X:`):**
   - Каталог: `X:\SDF-Studio_Backups\Beta1_2026-12-01\`
   - Исходники (распакованное дерево): `X:\SDF-Studio_Backups\Beta1_2026-12-01\src\`
   - Архив исходников: `X:\SDF-Studio_Backups\Beta1_2026-12-01\SDF-Studio_Beta1_Sources_2026-12-01.zip`
   - Release-бинарники `Beta 1`: `X:\SDF-Studio_Backups\Beta1_2026-12-01\bin_Release_Beta1\` (`sdf_studio.exe`, `sdf_studio_cli.exe`, `sdf_studio_tester_daemon.exe` и тестовые бинарники)
   - Снапшот тестового стенда KX-7900 (`P-040`): `X:\SDF-Studio_Backups\Beta1_2026-12-01\p040-agent-kx7900_snapshot\`
   - Манифест и контрольные суммы: `BETA1_MANIFEST.json`, `SHA256SUMS.txt`

2. **Компактное зеркало исходников (на `M:`):**
   - Каталог: `M:\Neyrosety\Conept-Art-3D-Modeler_Beta1_Bakup\`
   - Исходники (`src\`), архив `SDF-Studio_Beta1_Sources_2026-12-01.zip`, `BETA1_MANIFEST.json`, `SHA256SUMS.txt`.

## 2. Состав и исключения при резервировании

- **Включено в `src/`:** `VERSION`, `CHANGELOG.md`, `CMakeLists.txt`, `.mcp.json`, `.cmake_path`, `AGENTS.md`, `CLAUDE.md`, `BUILD_S0_OPTIONS.md`, `build.ps1`, `build_s0.bat`, `start.bat`, `stop.bat`, `engine/{CMakeLists.txt,compile_shaders.bat,imgui.ini,screenshot_s3.png,docs,include,screenshots,shaders,src,studio,tests,third_party,bench (кроме results)}`, `bench/`, `docs/`, `test/`, `screenshots/`, `assets/`, `tools/{screenshot.py,imagegen,sdf_studio_mcp,sdf_studio_tester}`, `voxel-clay/{index.html,package.json,package-lock.json,qa,research,src}`, `.agents/`, `.claude/`, `.foreman/`, `.workbuddy-ai/`.
- **Исключено из чистого дерева исходников:** `build/`, `.work/`, `engine/build/`, `engine/.work/`, `engine/bench/results/` (результаты `p040-agent-kx7900` сохранены отдельно в `X:\SDF-Studio_Backups\Beta1_2026-12-01\p040-agent-kx7900_snapshot\`), `tools/cmake-3.28.1-windows-x86_64/`, `voxel-clay/{dist,node_modules,public}`, `Protoype/`, `references/`, `elephant-goldfish-model/`, `research/`, `generated/`, а также временные каталоги `__pycache__`, `.pytest_cache`, `tmp`.

## 3. Результаты проверки сборки Beta 1 (Release)

- Инкрементальная пересборка всех целей `Release` и `sdf_studio_tester_daemon` (`EXCLUDE_FROM_ALL`) завершена с кодом `0`.
- Полный прогон `ctest --test-dir build -C Release --output-on-failure`: **`242/243` Passed**; единственный не прошедший тест в непрерывной серии — `#234 pen_strokes_g4_tests` из-за срабатывания аппаратного ограничителя `BENCH_LIMIT SLOW_BATCH measured_ms=54.059008 limit_ms=50.000000`.
- Повторный изолированный прогон `ctest --test-dir build -C Release -R "^pen_strokes_g4_tests$" --output-on-failure`: **`1/1` Passed (`12.58 sec`)**.
- Все студийные и документные тесты (`sdf_studio_viewport_hardware`, `sdf_doc_test`, `sdf_studio_workflow_test`, `sdf_studio_input_test`, `sdf_studio_materials_export_test`, `sdf_studio_creature_test`, `sdf_studio_repro_00`, `sdf_studio_agent_test`) прошли без ошибок.

## 4. Инструкция восстановления Beta 1 из бэкапа

1. Проверить целостность архива/файлов по `SHA256SUMS.txt`.
2. Распаковать `SDF-Studio_Beta1_Sources_2026-12-01.zip` (или скопировать `src\`) в целевой рабочий каталог на `M:`.
3. Сконфигурировать и собрать Release через `cmake -S . -B build` и `cmake --build build --config Release` (плюс `--target sdf_studio_tester_daemon`), либо запустить готовые бинарники из `X:\SDF-Studio_Backups\Beta1_2026-12-01\bin_Release_Beta1\`.
