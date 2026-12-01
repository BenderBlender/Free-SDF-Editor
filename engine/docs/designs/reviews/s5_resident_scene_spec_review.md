# S5 ResidentRenderScene — независимое ревью первого среза

24.11.2026. **LGTM для `prepare/certify` с зафиксированными ниже уточнениями root.**
Блокеров для начала `engine/include/render.h`, `engine/src/render.cpp` и CPU
tests нет. Проверен только первый раздел `s5_renderer_next_plan.md`; camera,
FP32/fallback queue, persistent GPU resources и готовый renderer этим gate
не принимаются. Полный renderer не требуется для приёмки малого owning API.

SHA256 прочитанного плана:
`254915c55a4f89794b7beb1be0f91b631de5b898c4e9f35fc2f82ff1c2a1f36e`.

## Владение и смысл сертификата

Согласованный вариант `shared_ptr<const PreparedData>` подходит, если private
construction создаёт собственные immutable bytes/metadata и не оставляет
внешних mutable aliases. `certify` вызывается на prepared scene, копирует raw
int16 и возвращает immutable snapshot, удерживающий именно этого owner. Входные
spans не сохраняются. Замена edits/program/placements/spacing создаёт новый owner;
старый certificate остаётся действителен только для прежней revision и не может
использоваться новой, даже при одинаковом размере ресурсов.

Owner identity подтверждает lineage/layout, **не происхождение raw от GPU**.
Связь переданных raw bytes с завершённым BAKE данной revision — явная доверенная
обязанность caller/scheduler. Структурно корректный другой atlas невозможно
распознать одним min/max. Прежние S4 selected/full-source, quantization и
`node_error` checks сохраняются отдельно; storage certificate их не заменяет.

До certify resident brick имеет Unknown sign. Missing lookup также означает
Unknown, а не Empty. После проверки raw exact min/max всех 512 узлов даёт
StrictPositive только при min>0, StrictNegative только при max<0; zero и mixed
остаются MayContainRoot. Последнее имя не обещает существование корня.
Неотрицательные трилинейные веса доказывают strict sign во всех 7³ ячейках,
включая их закрытые границы; ошибка относительно decoded cache равна нулю.

## Layout, память и общие узлы

Прочитаны действующие `brick_atlas_layout.h/.cpp`, `BrickProgram` и pack tests.
Нынешний pack запрещает повтор physical slot, но явно разрешает duplicate logical
brick. Prepare должен отдельно отвергать оба типа неоднозначного владельца,
сохраняя старый pack без изменений. Sparse holes внутри dense bounding lookup
получают UINT_MAX. Optional `AtlasSample` input необходим для побитового сохранения
старых bytes/constants, включая 32 preflight probes, offsets и 32-byte BAKE ABI.

Размеры осей, разности bounds, произведения grid/extent, record offsets и bytes
вычисляются checked uint64/size_t до allocation и narrowing. Все views с uint32
byte addressing проверяются на весь record и соответствующий предел до allocation.
Нельзя сначала выделить giant dense lookup, а затем обнаружить переполнение.
Ограничения конкретного readback helper не становятся глобальными пределами
renderer. World samples сохраняют формулу S4 `float(lattice_base+local)*spacing`.

Certify проверяет весь физический atlas: occupied !=−32768, unused ==−32768,
каждый общий lattice node имеет одинаковый raw code. Проверка только face
neighbors недостаточна при sparse holes. Предложенные 13 half-neighbors полны:
пересечение узлов возможно лишь при смещении brick по каждой оси −1/0/+1;
каждая неупорядоченная соседняя пара посещается один раз. Face содержит 64 общих
узла, edge — 8, corner — 1, в том числе без промежуточных face neighbors.

## Проверяемые признаки реализации

- Старый pack вызывается независимо с теми же program/placements/samples:
  подготовленные bytes и constants совпадают побитово. На реальном fixture
  все 1456 lookup entries адресуют прежние jobs; permutation сохраняет logical field.
- Negative cases: logical/physical duplicate, неверный slot/range, checked
  size overflow, sparse hole, sentinel в occupied/unused, несовпадение face,
  отдельно edge-only и corner-only соседей с дырками.
- Ownership cases: изменение/уничтожение входных containers не меняет snapshot;
  изменение raw после certify не меняет certificate; новый owner не принимает
  старый certificate. Strict ±, zero/mixed и Unknown проверяются раздельно.
- Реальный S4 source certificate остаётся активным. CPU min/max сравниваются
  с независимым raw enumeration; новая реализация не служит собственным эталоном.

Проверены согласованность уже сохранённого `expected-summary.json` и SHA его raw
источника: 1456 jobs, 745472 occupied nodes, 714 StrictPositive, 0 StrictNegative,
742 MayContainRoot. Размер raw — 1490944 bytes; unique world nodes=525393,
duplicates=220079. Последнее означает occupied−unique и не равно числу pairwise
neighbor comparisons; эти метрики нельзя механически сравнивать.

SHA256 raw baseline:
`4b17b1f894e14e81aa7ce64ce3bb729464b2ecc29847148dc1f7a62497e0f4b9`.
SHA256 expected summary:
`87e2bdda7060b4ae91a01ba852a2218dc9f92e1530140c91cd487a8415247530`.

Reviewer не изменял core code и не запускал сборку/GPU. Эти baseline числа не
являются результатом ещё не проверенного ResidentRenderScene implementation.
