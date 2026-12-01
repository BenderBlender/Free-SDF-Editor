# S5 camera frame — независимое source review pack, transport и shader

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM по текущим исходникам рассмотренных компонентов. Открытых блокеров нет.** Найденный при выделении fixture пропуск закрытия anonymous namespace исправлен автором и перечитан; проверки размеров входных spans также добавлены. Сборка, CPU/native tests, GPU, debug layer и Fraction verifier ревьюером не запускались. Этот вывод разрешает интеграционную проверку, но не заменяет числовую или аппаратную приёмку кадра.

Scope: `PackedCameraScene`/`pack_camera_scene`, `test_camera_scene_pack`, `camera_frame_readback.{h,cpp}`, `GuardedComputeQueue::begin_timing/end_timing`, `render.hlsl`, перенос S4 fixture в `oracle_atlas_fixture.{h,cpp}` и его использование прежним atlas bench. В появившемся `render_bench.cpp` отдельно просмотрен путь source checks → certify → pack → frame и единственный guarded entry point; полный review его camera generation/JSON/hash/parser здесь не заявляется. Основание — reviewed `s5_camera_frame_spec.md` и `camera-frame-wire-decision.md`.

## Владение, packing и bounds

- `PackedCameraScene` создаётся только friend packer и отдаёт const snapshot/bytes. Packer сначала копирует certificate: raw и summaries становятся собственными vectors, resident Data остаётся shared immutable. Metadata, atlas extent и raw transport читает только из одного pack. Замена исходного certificate не перепривязывает уже собранный pack.
- Header128 и tables32/4/12 сериализуются явными little-endian words; native struct padding не копируется. Counts, products, offsets и additions проверяются до metadata allocation/narrowing. Таблицы не могут адресовать appended rays. Summary sign пересчитывается из min/max, sentinel и неверный диапазон отвергаются.
- Bounds вычисляются в int64 из first/count и pitch7, затем проверяются относительно int32. Для пустой prepared scene logical counts/grid/bounds нулевые; остаётся допустимый physical atlas с sentinel nodes, но renderer не читает его как resident geometry. Полностью нулевая texture allocation transport не поддерживается и не требуется этой prepared scene.
- Transport проверяет width×height в uint64, точное число rays, tau12…24, metadata и общий input≤4MiB, output≤2MiB. Отсюда rays≤5461, и outputWords/index/batch increments не переполняют uint32. Каждая texture dimension проверяется до UINT16 narrowing, raw texel product — division bound до multiplication.
- Padded footprint проверяется отдельно от raw bytes: actual GetCopyableFootprints size≤2MiB, row count/row bytes/depth соответствуют description; последний используемый byte входит в allocation. Слои и строки копируются с actual RowPitch/slice pitch/Offset, X остаётся быстрым. Fixed64²RGBA8 matcap даёт256bytes/row и16384bytes без скрытого превышения cap.
- CPU tests проверяют конкретный176byte packet, signed coordinates, job fields, summary, reserved0, deep ownership после замены источника и empty header. Они не заявляют coverage всех отказов cap/overflow; эти ветви просмотрены по исходнику. Результата исполнения tests этот review не содержит.

**Trusted length contract:** `b0.input_bytes` transport получает из фактического собственного input vector; root-SRV allocation создаётся ровно той же длины. HLSL `CameraRenderIO.input_bytes` копирует эту доверенную длину. Недоверенные header.sceneBytes и table offsets ограничиваются ей. Второй независимый shader size source/root-SRV GetDimensions не требуется. CPU reader имеет фактическую длину своего span; atlas texture extent HLSL получает через GetDimensions. Соответствующая неточная формулировка в `s5_camera_ray_code_review.md` исправлена.

## GPU transport и guard

| Этап | Проверенная последовательность |
| --- | --- |
| Upload/equality copy list | begin timestamp → raw upload в atlas → atlas COPY_SOURCE → полный raw copy в readback → atlas readonly SRV; matcap/input upload и output seed → end/resolve → submit(budget) → duty rest |
| CPU equality | Fence завершён до Map. Все physical raw rows восстанавливаются в vector и сравниваются целиком с snapshot. Несовпадение бросает исключение до первого render Dispatch. |
| Render | Один неизменяемый atlas, input и matcap. Каждый batch использует reset после fence, bindings,10constants, Dispatch(1) с8threads, submit(budget), duty rest. FirstRay увеличивается на8; shader отбрасывает последний partial tail. |
| Final readback | Отдельная begin/end пара вокруг output transition/copy; submit(budget), duty rest, затем Map. Проверяются magic/version/rayIndex/Written каждого packet. |

Root signature согласована с shader: root t0 ByteAddressBuffer; descriptor table t1 Texture3D R16_SNORM и t2 Texture2D RGBA8; root u0 structured uint buffer;10words b0; linear clamp sampler s0/mip0. R16 SNORM field использует Load, matcap — SampleLevel. Проверяются требуемые texture format features и FP64. Все descriptors/resources живут до завершения fence и CPU readback.

Texture states корректны на compute queue. Input/output buffers могут decay в COMMON между ExecuteCommandLists; implicit promotion для следующих SRV/UAV accesses допустим. Final explicit UAV→COPY_SOURCE также допустим: D3D12 разрешает promotable BeforeState у resource, уже находящегося в COMMON. Основание: [Microsoft, Resource barriers — Common promotion/decay и Performance implications](https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12). Это не требует изменения кода.

Извлечение begin/end оставляет прежние timestamps и Dispatch без изменения. `submit` сохраняет Execute/Signal, guarded fence, device check, readback пары timestamps и `budget.after_batch`. У новых copy-only lists есть ровно одна пара и прежний rest. В просмотренном native entry point hardware вызывается внутри одного `run_guarded_bench`; BAKE и frame получают один budget, вложенного guard нет. Thresholds не меняются.

Названия timing полей следует читать буквально по source scope: `upload_gpu_ms` включает raw equality copy и начальные copies; `readback_gpu_ms` относится к final output copy. `pipeline_setup_ms` начинается с входа transport и включает проверки/device/root/PSO, а не только CreateComputePipelineState. Это ограничение измерения, не геометрический дефект.

## Shader и packet96

- Geometry header скопирован из reviewed candidate побитово. HLSL entry point имеет `[numthreads(8,1,1)]`, согласованный с transport. Guard индекса precedes stores; base=ray×96 ограничен host allocation. Все96words предварительно обнуляются; Written записывается после payload. Нет native struct serialization или требования8-byte alignment у double.
- Low/high words double, interval quadruples, event7words, i32 bits и float bits соответствуют frozen layout. Поля82…95 остаются0. Cell/provenance/time/flags идут из initialized geometry result; serializer не изобретает enclosures. Packet completion gate не является проверкой геометрии — нужен независимый verifier.
- Miss/Invalid/Unresolved сохраняют геометрический status и заданные диагностические цвета. Shade failure у Hit/Coincident меняет stage/reason/detail, сохраняя сам Hit и исходный cell reason в detail. Enclosures/provenance не меняются shading.
- Representative берётся из local box midpoint в указанной double ассоциативности; затем lattice→world и view depth `(x+y)+z`. Diagnostic float copy не участвует в proof. RepresentativeValid выставляется лишь при finite depth/copies; при отказе поля остаются0.
- Gradient interval вычисляется от тех же integer-node trilinear coefficients и всей local box через guarded cell arithmetic. Regular/Uncertain/Singular взаимоисключающие; порога малой длины нет. Scalar analytic gradient использует фиксированный порядок double операций; world gradient делится на spacing, view vector масштабируется max component до float normalize. Неудача finite checks даёт ShadeArithmetic, не Miss.
- Matcap bindings, UV signs, linear clamp/mip0, saturate, nearest-byte quantization и alpha255 соответствуют spec. Допуски normal2e−5/color2bytes/representative-depth2ULP не проверялись исполнением: они остаются отдельным all-pixel gate.

## Извлечение S4 fixture

В helper сохранены1000edits,1456jobs, permutation37/17, extent104×112×64, selected loop по всем745472nodes,1024 stratified full-double checks от `oracle_field` и32 hardware probes. Independent double reference читает исходные OracleEdit и собственные формулы primitives/CSG; selected check использует прежний native evaluator, поэтому его нельзя переименовывать в full-double oracle.

Прежний atlas bench оставляет warmup+3 measured runs, source checks/certify на первом raw, probes на каждом, raw equality между repeats, direct lookup/physical-offset/minmax checks и50ms threshold. Helper содержит CPU/data logic, без нового GPU runner. Новая validation summary накапливает counts только после успешных checks; source_checks_count включает selected+double, probes учитываются отдельно. `passed` — сводка вызовов текущего fixture, а не самостоятельный certificate происхождения произвольного raw.

Во время review исправлены два замечания: закрыт anonymous namespace перед global `OracleAtlasFixture::Impl`; public verify methods теперь проверяют точные lengths texels/samples до индексирования. Дополнительно native render path проверяет размеры, вызывает все три checks на одном atlas, сверяет accepted raw hash, затем certify/pack и exact reupload. Allnodes+1024 не заменены parity или хешем.

## Оставшиеся integration gates

Компиляция C++/HLSL и focused/regression tests; reviewed camera/JSON/hash/parser code; два полных64×36 ordinary guarded runs; manifests и raw equality; независимый all2304pixel Fraction first-root/witness/status/field verifier и display checks; status/depth/normal/cell visualizations. BENCH_LIMIT, incomplete packet или удачная CPU/GPU parity не закрывают эти gates. Source LGTM не объявляет production-ready renderer, FP32 acceptance или screenG1.

## SHA-256 рассмотренного состояния

Ниже исходный source snapshot этого review. Последующий source appendix после таблицы не объявляет прежний измеренный DXBC построенным из новых файлов.

| Файл | SHA-256 |
| --- | --- |
| `engine/include/render.h` | `6a4fa41d19828c12cbb008c0a59c45035d8b5b437d30d3279a56c7b327214649` |
| `engine/src/render.cpp` | `a349e8d8564e4e7b2bbfa8fa6dfd9949631c799f9f5180454be4d3c50a28b670` |
| `engine/tests/test_camera_scene_pack.cpp` | `255074f5ea0d5d81fbe56664659d9bc3bbe0d9835608a6c1a8e3c4cfb25d3dfa` |
| `engine/bench/camera_frame_readback.h` | `d33617f2083663dd031f530a7c343f3e740448377c693a34954d40a5a9274324` |
| `engine/bench/camera_frame_readback.cpp` | `4fa644553750d378bebd3d85e2fe5da38d2d9d61c3b6079e5d355f0a4ad41061` |
| `engine/bench/bench_d3d12.h` | `f56614e1fb0cd4078b050e9fa5c5c193696c35eb1357d7695ae402aeb2e8a494` |
| `engine/bench/bench_d3d12.cpp` | `bc36e0ee51dfe26c36eb90505d7d3d92863f23b592dc0af42674840dcc69a117` |
| `engine/shaders/camera_render_layout.hlsli` | `4da36035d694535285dca808c4022af879c161f7494d7becef3fd011f16eeac7` |
| `engine/shaders/camera_ray.hlsli` | `4959282abe73adc54ac5361c4bfe01b519a1d2e04a599906768e64db1f33e22b` |
| `engine/shaders/render.hlsl` | `65ccb0c636858cf373594f9b657dea8b5e47c2ea88d6c8cded89e49eac742134` |
| `engine/bench/oracle_atlas_fixture.h` | `0c7bf35dd01bca5511ee2044911bbc2e946427b986bcda7068737f26e8a8bb25` |
| `engine/bench/oracle_atlas_fixture.cpp` | `95f80d860b4cb2203fba359b8715bef9dd0796f596b4a8b241e888ff6a42107e` |
| `engine/bench/atlas_oracle_bake_bench.cpp` | `e173939df7827697499912fbf655f537a463a5a8b63eb6a85647b4fc06acf058` |
| `engine/bench/render_bench.cpp` | `ebf5723452c956c2edad223e7aeadb7e3a1210aea106712445f3fe78b27db760` |

## Последующее перечитывание Astra F1/F2: только source

Текущие исправления F1/F2 обнаружены уже на диске; reviewer их не вносил и не устанавливает авторство. Root отдельно выясняет provenance правок. Файл измеренного603416byte shader не считается автоматически построенным из этого состояния: нужен freeze и fresh build.

F1 закрыт по current source: `atlas_texture_readback` теперь отдельно измеряет initial input/atlas/sample seed copies и final atlas/sample readback copies, каждый через прежний submit(budget) и rest. BAKE и sample dispatch timings остаются отдельными. Проверены states/reset/fence и границы source/readback после этих новых submission boundaries. Это закрывает пробел historical GPU used_ms/duty, который ранее охватывал лишь dispatch, при сохранении hardware caps и guard thresholds.

F2 закрыт по current source: после gradient classification shader проверяет RepresentativeValid до singular/uncertain diagnostic return. Невычислимый depth поэтому сохраняет ShadeArithmetic, normal flag при успешной classification остаётся; геометрический Hit/enclosures не меняются. Например finite display eye.z=forward.z=FLT_MAX и zero-node cell больше не маскирует depth overflow цветом NormalSingular. Runtime repro reviewer не выполнял.

| Current source-only файл | SHA-256 |
| --- | --- |
| `engine/shaders/render.hlsl` | `fd5803cdd678bcfac0c8ef30b12ec9e59adf800ac769d0533eb382f3f1ea473f` |
| `engine/bench/atlas_texture_readback.cpp` | `53eed2405718eec7862b7f5458766a95aa43e12bfdec01a61841681bd9b9bda7` |
| `engine/bench/atlas_texture_readback.h` | `1612eb3ac792fb8b6d1c346b837bb20b2e5da9185e06a6e66d8f9463a568d356` |
