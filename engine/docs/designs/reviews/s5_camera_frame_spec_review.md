# S5 camera frame — независимое ревью дополнения

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM: документ уточняет approved camera-ray contract без нового численного/архитектурного блокера.** После закрытия предыдущего camera-cell gate можно реализовывать выбранный root reference frame path. Это review спецификации, не приёмка будущего renderer, runtime или изображения.

Проверены `s5_camera_frame_spec.md`, соответствующие §§3–6 `s5_camera_ray_spec.md`, inventory `.work/camera-frame-integration-plan.md` и существующий ownership API `engine/include/render.h`. Решение exact raw reupload/narrow guarded transport принято root; оно здесь проверяется, а не заменяется новой архитектурой.

| Контракт | Вывод |
| --- | --- |
| Snapshot binding | Existing BAKE/S4 source checks → certificate → metadata из этого certificate → exact raw upload → полный raw equality readback **до render** сохраняют связь summaries с конкретной texture. Повторный BAKE запрещён. Immutable scene/pack/resources живут вместе; новых фиктивных generation полей нет. |
| Layout/caps | Checked integer lattice bounds не восстанавливаются из float world bounds. Jobs/summary/rays сериализуются явными словами, texture/record ranges проверяются до Load. Независимый подсчёт: raw1490944bytes; padded row-footprint upper bound1835008bytes; frame884736bytes. Все входят в отдельные2MiB caps, input остаётся4MiB. |
| Packet96 | Интервалы offsets покрывают ровно0…95 без повторов. LE low/high words допускают odd double offsets при явной scalar serialization. Prepared cell Entry/Exit сохранены также для Crossing/Unresolved и служат исходными witnesses для symbolic provenance;96слов достаточно без скрытого rounded t. Written, flags, zero-reserved и точный record count позволяют отвергнуть неполную запись. |
| Status/region semantics | DDA/Lookup/Cell/Shade namespaces разделены. Missing и numerical refusal не превращаются в Miss; shading diagnostic сохраняет geometry Hit/Coincident и исходный cell reason. Brick-level region отделена от cell enclosure. Coincident явно сохраняет legacy U=[0,1], но global/positions относятся первому Entry. Debug данные последней cell у final Miss не выдаются за root bounds. |
| Composed traversal | Pitch7→pitch1 получает один и тот же raw ray, exact Entry/Exit seams проверяются comparator. Strict sign512nodes исключает корень на всём закрытом brick. Right-endpoint Hit возвращается до следующего missing lookup. Ownership/ties и bounds42/306/19 согласованы с approved DDA; synthetic64/epsilon/prefix-resume не вводятся. |
| Camera/depth | Сохранённые raw32 O,D задают математический ray. Рабочий representative вычисляется из local enclosure в double; binary32 copy используется для отображения, не для root proof. Linear view depth вычисляется из representative/world basis и не отождествляется с t ненормированного D. |
| Normal/matcap | Gradient аналитический от победивших восьми nodes. Interval regular/uncertain/singular classification не использует epsilon. Max-component scaling перед float normalization защищает tiny direction; явный arithmetic diagnostic сохраняет geometry result. Matcap — настоящая texture с зафиксированными sampling/Y/quantization правилами. |
| Display vs geometry | Допуски2ULP/2e−5/2RGB bytes относятся только к representative/depth/normal/filtering. Raw geometric intervals и provenance требуют exact Fraction containment. Нормаль/depth/цвет проверяются по тому же representative и nodes, а не по другой поверхности. |
| Evidence/guard | Каждый ортографический и перспективный вид — отдельный полный64×36 run. Все2304pixels проходят independent AABB/midpoint/polynomial/Sturm проверку; unresolved остаются в изображении и статистике. Upload/BAKE/trace/shade охвачены существующим guard, который не расширяется и не обходится дроблением по процессам. |

Единственная отмеченная двусмысленность устранена автором до финального чтения: counter overflow теперь однозначно означает Unresolved/DDA32 даже после локального solver Hit; counts не wrap/saturate. На фиксированном fixture он недостижим. Других обязательных правок документа нет.

В будущей интеграции особенно важны четыре проверки: actual raw upload/readback equality; missing непосредственно после закрытого boundary root; сохранение Entry/Exit/provenance при stageShade; различение field geometry и representative display в offline checker. Данные проверки уже включены в документ, новые критерии приёмки не добавляются.

Проверенный SHA-256 `engine/docs/designs/reviews/s5_camera_frame_spec.md`:

`87c2ea4e7f2fbb689ab35044db813e8c57fa252bcd0f088f5cf441d0e1969207`.

Renderer source не создавался, сборки/GPU не запускались. Реальная готовность camera-cell gate и hardware guard outcomes фиксируются root отдельно; настоящий LGTM не подменяет их.

## Дополнение: конкретный input wire перед coding

Прочитан `.work/camera-frame-wire-decision.md`, SHA-256 `f0d55be93b703ed1019d8af9de64d45a7d164cd0fa38b42c4ef7cb816b9dafba`. **LGTM этой конкретизации; обязательных правок нет.** Она не меняет output96, ray/first-root contract, cap/guard или существующего владельца scene.

- `PackedCameraScene` владеет собственной копией certificate и immutable metadata bytes; transport получает один объект и извлекает обе части из него. `CertifiedRenderScene` уже хранит собственные raw/summaries и shared immutable scene owner, поэтому копия не зависит от дальнейшего изменения исходного readback/certificate variable. Copy cost явно входит в CPU pack.
- Header32u32 покрывает128bytes, magic соответствует LE `SCN5`; offsets кратны4. Job32/lookup4/summary12 tables ограничены **sceneBytes**, поэтому проверка не может разрешить чтение rays вместо оборванной metadata записи. Header length согласован с actual pack, b0 inputBytes ограничивает appended ray/display ranges. Count/product/offset narrowing checks сохраняются.
- Display13rawu32 действительно содержит spacing+четыре3D vectors; b0 имеет10u32/40bytes. Для actual1456-job/1456-lookup fixture metadata=70016bytes, rays=73728bytes, display=52bytes, суммарный input=143796bytes при плотной укладке — ниже4MiB cap. `rayCount=width*height`, `outputWords=rayCount*96` проверяются до allocation и в shader. Это входная конкретизация, не изменение96-word output.
- Empty certified scene допустима существующим `ResidentRenderScene` при отсутствии placements: logical counts/grid/bounds нулевые. Новый header позволяет обработать её без invalid zero-extent DDA. Raw ray всё равно должен пройти finite/nonzero-D/near-far validation; только valid ray даёт Miss. Physical atlas extent/raw остаются данными того же certificate и не выводятся из logical emptiness.
- Явный readonly `CameraRenderIO` на CPU сохраняет lifetime/ownership связь со snapshot и исключает mutable global active scene. HLSL binding wrapper не меняет shared geometry algorithm или numerical proof. Как и в основном spec, malformed record lengths и Missing должны отказывать до field Load; summary, ray и output диапазоны не объединяются в один разрешающий bound.

Достаточные focused проверки реализации уже следуют из контракта: metadata range у границы sceneBytes/appended rays; несогласованные counts/lengths и checked products; empty scene с valid и invalid raw rays; жизнь pack после изменения/уничтожения исходного объекта. Code/core/CMake в этом дополнении не изменялись, runtime не запускался.
