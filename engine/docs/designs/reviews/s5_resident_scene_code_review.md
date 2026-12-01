# S5 ResidentRenderScene — независимое ревью core API

24.11.2026. **LGTM для core API и интеграции в S4 bench.** Блокирующих дефектов в
проверенной реализации prepare/certify не найдено. Сверено с первым срезом
плана и уточнениями `s5_resident_scene_spec_review.md`. Финальные 13 CPU tests
также прошли review исходников; их исполнение сюда не входит.
Reviewer не изменял core code и не запускал сборку/GPU.

## Владение и сертификат

`Data` закрыт, создаётся внутри prepare и публикуется только через
`shared_ptr<const Data>`. Pack владеет bytes, jobs/lookup/slot ownership также
собственные; program и входные spans не сохраняются. Optional samples передаются
неизменённому pack, поэтому metadata не меняет старые bytes/constants.

Certify сначала проверяет размер, затем копирует raw и проверяет уже собственную
копию. CertifiedRenderScene удерживает тот же prepared owner и собственные
raw/summaries; доступны только const views. `belongs_to` сравнивает owner identity,
а новый prepare создаёт новый owner даже для одинаковых входов. Старый certificate
остаётся связан с прежней revision. `scene()` сохраняет lifetime владельца.

Header явно относит связь с фактическим BAKE к caller. Код не объявляет
проверку происхождения raw или ошибки исходного SDF. До certify summaries
отсутствуют; Missing lookup не превращается в известный знак.

## Bounds и адресация

Job-count byte limit проверяется до создания metadata. Logical uniqueness проверяется до pack; physical uniqueness, допустимость
slots/extent и lattice/world samples обеспечивает неизменённый pack. Размер
оси вычисляется через int64 разность, dense product ограничен
`UINT32_MAX/sizeof(uint32_t)` до выделения lookup и вызова pack. Product helper
проверяет делением до умножения; narrowing безопасен после проверки.

Texel/slot-owner products проверены относительно size_t byte capacity. Job count
и packed bytes уже ограничены pack, поэтому последующие resize, job-byte product,
uint32 job IDs и полный memcpy range не переполняются. Linear offsets используются
только с проверенными координатами и extent. Public physical_offset отдельно
отклоняет неизвестный job и local≥8. Lookup использует int64 relative и проверяет
границы до linear; пустой grid возвращает Missing без деления/индексации.

World bounds используют тот же порядок integer lattice → float → spacing,
что существующий S4. Промежуточный int64 не меняет значение прошедшего pack
int32 lattice. Нет искусственного уровня LOD или ограничений камеры.

## Raw и швы

Сканирование каждого occupied слота читает ровно 512 узлов, исключает −32768
и вычисляет exact int16 min/max. StrictPositive/StrictNegative используют
строгие сравнения; zero и mixed дают MayContainRoot. Все незанятые физические
слоты проверяются на sentinel; они не смешиваются с missing logical cells.

Лексикографическое условие выбирает ровно 13 half-neighbors. Для положительного
смещения соответствующая local coordinate равна 7, для отрицательного — 0,
для нулевого перебирается 0..7. Соответствие `q=p−7*delta` точно сохраняет
глобальный lattice key. Это покрывает face 64, edge 8 и corner 1 общих узлов даже
при sparse holes. `brick±1` безопасен из более узкого lattice-domain контракта
pack; деление lattice_base/7 точно и для отрицательных bricks.

Pair counter отделён от числа уникальных дубликатов. Для полного grid 26×14×4
математическое ожидание — 303740 сравниваемых пар узлов; baseline 220079 означает
occupied−unique и имеет иной смысл.

## Интеграция в существующий S4 bench

Прочитан `atlas_oracle_bake_bench.cpp`: hardware вызов использует прежние
s4 bake/sample shaders, packed bytes/constants и guarded helper.
После получения raw остаются независимые проверки всех 745472 selected samples,
1024 full-double samples и 32 trilinear probes; certify их не заменяет.
Новый слой добавляет prepared/certified ownership, полный address crosscheck
по старой формуле atlas_offset и прямой raw min/max scan каждого job.
Последующие BAKE repeats побитово сравниваются с первым raw snapshot.
Проверка принадлежности фактическому запуску остаётся в caller bench.

Reviewer прочитал сохранённые root результаты Release и Debug, не запуская
стенд: оба raw SHA совпадают со старым S4 baseline; все 1456 min/max/class
совпадают с независимым expected-summary. В обоих результатах 714 positive,
0 negative, 742 may-contain-root, 303740 pair checks и 0 unused nodes.
CMake включает src/render.cpp в основной engine target.

## Дополнение: финальные CPU tests

**LGTM** для 13 TEST_CASE в `test_resident_render_scene.cpp`; подключение
подтверждено в `engine/tests/CMakeLists.txt`.

- Реальный 1000-edit fixture сравнивается с прямым прежним pack, включая
  32 samples и побитовые constants. Независимые фиксированные offsets/размеры,
  все 1456 logical entries, lattice/slot coordinates и world bounds исключают
  чисто формальную parity двух одинаковых вызовов. Перестановка slots сохраняет
  программы и logical ownership.
- Проверены duplicate logical/physical, большой dense grid, negative bounds и
  Missing внутри/снаружи grid; wrong raw length, empty placements и public
  physical-offset limits. Exact ± min/max, all-zero/mixed и occupied/unused
  sentinel имеют самостоятельные ожидания.
- Lifetime test уничтожает program и меняет входные containers после prepare;
  затем перезаписывает raw после certify. Сохранившиеся bytes/code и owner
  identity проверяются отдельно от совпадения extents новой revision.
- Seam cases охватывают 3 face, 6 edge и 4 corner half-neighbor направления,
  включая смешанные знаки delta. Для диагональных пар face neighbors отсутствуют,
  физические slots разнесены. Mixed-radix коды глобальных координат уникальны
  в диапазоне 1..3375; increment одного общего узла остаётся допустимым code,
  поэтому ожидаемый отказ проверяет именно несовпадение шва.
- Expected pair count получается пересечением всех пар integer node-boxes,
  без production lookup и списка 13 направлений. Для полного fixture отдельно
  подтверждаются формула и множество unique nodes, 303740 pair comparisons
  и отличие от 220079 повторных записей. Это разные независимые ожидания.

Reviewer тесты не запускал. Прочитанные hardware результаты не заменяют их
исполнение; данное LGTM не объявляет рабочую камеру или renderer.

## SHA256

- `engine/include/render.h`: `7c619021e8ea05d7439151a0a74ddd89fb77478755152463362fc7b0b4b29e11`
- `engine/src/render.cpp`: `626478d65a71a54c98d8d189c4144616d00375cbb8e9015579c3b92751a50bc9`
- `engine/bench/atlas_oracle_bake_bench.cpp`: `c6db9fee99ea03646cb86ff735b388231399bd349797fa9e0a71f647b8e36616`
- `engine/tests/test_resident_render_scene.cpp`: `b1d0f48c854d8d2cdcf87603a5ede84eb0a79553b6756b81f3b9adf48e3ee8cc`
