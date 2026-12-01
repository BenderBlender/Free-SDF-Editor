# Camera cell prepared helper — независимое ревью

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM по исходникам кандидата, интегрированного prepared helper и CS patch. Блокирующих замечаний нет.** Рефакторинг сохраняет публичный first-hit контракт и удаляет повторную exact подготовку из GPU fixture. Сам source review не доказывает уменьшения PSO latency или успешного аппаратного прогона: runtime evidence фиксируется отдельно под прежним guard.

Прочитаны `.work/camera_cell_prepared_candidate.hlsli`, `.work/camera-cell-prepared-cs.patch`, `.work/camera-cell-prepared-refactor.md`, текущий integrated adapter/CPU fixture/GPU wrapper и факты PSO локализации из `.work/camera-cell-debug-astra60.md`. Ревьюер не интегрировал кандидат, не изменял корпус/ядро/guard и не запускал compiler/native tests/GPU.

| Проверка | Вывод |
| --- | --- |
| Public validation priority | Shared validator проверяет все8 node ranges, затем tau12…24. Public wrapper вызывает его **до prepare**. InvalidNodes10 и InvalidTau12 сохраняют прежний приоритет даже при одновременно invalid state. Initialized hit/local region/counters/provenance совпадают с прежними отказами. |
| Prepared seam | Helper принимает только непосредственный неизменённый результат `camera_cell_prepare`, включая failed prepare. Он не разрешает внешние вручную собранные intervals и не заменяет membership/factory proof. Повторная дешёвая nodes/tau validation сохраняет приоритет на helper входе; при failed prepare переносятся status/reason/detail без search/map. |
| Out controls | Все поля controls инициализированы до любого return: b[4]=[0,0],lo0,hi1,depth0. После valid nodes/prepare controls строятся ровно один раз, и именно они идут в search и GPU packet. Malformed nodes/tau и failed prepare не оставляют неинициализированных выходов. |
| Strict-sign cull | Controls теперь вычисляются и для uniformly signed nodes, поскольку старый GPU fixture уже сериализовал их отдельно. Culling всё ещё после membership; output остаётся Miss/reason0/visited1/depth0/U[0,1]. Никакая неопределённость controls не подменяет строгий eight-node certificate. Valid prepared coordinate/node domain конечен и ограничен, поэтому дополнительное вычисление не меняет математический результат публичного cull. |
| Unchanged numerical path | Independent text comparison подтвердил дословное совпадение prepare/field/controls/map functions и всего post-search validation/mapping/provenance хвоста. Frozen event/quotient/mul/search helpers, exact masks, safe clipping, underflow и symbolic root1/6 не изменяются. |
| GPU wrapper | writeTrace делает один prepare, один prepared-helper call и сериализует возвращённые controls/hit. Отдельный zeroFaces integer mask остаётся диагностикой; redundant controls/public-wrapper call удалены. Layout138words, serializers, counters/status/provenance outputs,23mul cases и полный workload не меняются. |
| Cross-path verification | CPU fixture остаётся prepare+diagnostic controls+public first_hit. Поэтому CPU/GPU packet parity продолжает сопоставлять разные входные пути; independent Fraction checker по-прежнему обязателен. Сопоставление с прежним успешным raw JSON дополнительно подтвердит отсутствие output drift. |
| C++/HLSL interface | `CAMERA_CELL_OUT(Type)` даёт `Type&` для C++ и `out Type` для HLSL, macro удаляется в конце header. Helper присваивает все out fields, не читая исходное значение; C++ и HLSL copy-out semantics поэтому согласованы при обычном неалиасном caller. Compile подтверждение остаётся частью root gate. |

Уточнение scope: старый GPU fixture не имел отдельного корректного controls-контракта для произвольных malformed nodes/tau; корпус78rays содержит valid input. Новый helper задаёт для таких отказов безопасные initialized controls. Публичные InvalidNodes/InvalidTau/InvalidMask semantics должны остаться прежними. Это не заявление full GPU refusal coverage.

Перед аппаратным запуском достаточно targeted проверки public/prepared equivalence на прежнем корпусе и focused отказах, включая failed prepare и initialized controls, затем offline DXC/IR size measurement. После изменения shader — один полный guarded run и прежний Fraction/selftest gate. Уменьшение DXBC/IR не разрешает повышать лимит, переносить PSO за watchdog или объявлять устранённой причину задержки без измерения.

## Дополнение после интеграции root

Повторное чтение подтвердило: integrated `engine/shaders/camera_cell.hlsli` побайтово равен reviewed candidate. Обратная подстановка единственного CS hunk с исходными CRLF line endings восстановила shader SHA-256 `a66a03e0e2ef1c08ed2a443a2e9d9e71436da813a5ba45a220dc9d59b1a322b6`, поэтому других изменений GPU wrapper нет. Public CPU fixture сохраняет прежний duplicate diagnostic/public путь.

Добавленный CPU test действительно проверяет seam отказа: Active state помечается Done, **затем вызывается настоящий prepare**, его результат передаётся prepared helper. Предварительно загрязнённые controls (42/depth99) обязаны стать b[4]=0,lo0,hi1,depth0; проверяются InvalidState100,cells0,enclosure_valid0. Это проверка полного initialized out-result без ручной фабрикации prepared intervals. Existing node/tau/mask negative tests сохранены.

CLI `--cpu-json PATH` — отдельный явный режим для offline сравнения101 CPU packets со старым baseline. `cpu_only` по умолчанию false; no-argument и `--json` сохраняют прежний полный guarded сценарий. В CPU-only режиме device/compute не вызываются, но JSON явно содержит `gpu_executed=false`, `gpu_ms=null`, `gpu=null`, `parity=null`; stderr также сообщает gpu_not_executed. Независимый hardware checker требует `gpu_executed=true`, поэтому такой dump не может выдать CPU-only сравнение за аппаратную приёмку. CPU-only также остаётся внутри `run_guarded_bench`; hardware guard и рабочий корпус не обходятся и не сокращаются.

LGTM распространяется на перечисленные integrated hashes. Ревьюер не запускал новые native tests/GPU и не подменяет source-review сообщёнными root runtime результатами; raw equality/regression/Fraction reports полного gate должны храниться отдельно.

## SHA-256

| Файл | SHA-256 |
| --- | --- |
| Baseline `engine/shaders/camera_cell.hlsli` | `0b960359f02cbdb52911b838c8b143c5e03a0aa95c54eaad819b426c5c15cfa9` |
| `.work/camera_cell_prepared_candidate.hlsli` | `b0b61af787341255fb77223c0d322c911ad17df24d6aee719088db0f6d946735` |
| `.work/camera-cell-prepared-cs.patch` | `9da9bbcd72712abcd2640f8f754449f14ad27181e8470776054e85fbac634ccd` |
| `.work/camera-cell-prepared-refactor.md` | `a97d5b51d197b56647ae99eec3f9de7b5882b80e50a2eddb7629c90bfb90aa0d` |
| Integrated `engine/shaders/camera_cell.hlsli` | `b0b61af787341255fb77223c0d322c911ad17df24d6aee719088db0f6d946735` |
| Integrated `engine/bench/camera_cell_cs.hlsl` | `f152c35ac436a18800b1fcea04ec6376a027f4344bf18a040222ffee5c14da0a` |
| `engine/bench/camera_cell_bench.cpp` | `9db526e16e4e988ffba71204730eabdfe4cfa5a6b5a84b4757f4b75b6b79b913` |
| `engine/tests/test_camera_cell.cpp` | `4c458b9b33c893b75d020eb5c50b03c91297a55b079a946de593d012c99e8e9b` |
