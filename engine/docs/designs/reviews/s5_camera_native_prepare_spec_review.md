# Native camera-cell prepare: независимое design review Астры 6.0

2026-11-24. Read-only EGM-style review до реализации. Прочитана целиком `engine/docs/designs/reviews/s5_camera_native_prepare_spec.md`, SHA256 **61bc122667bb4af39bc7147818935f37fd2261d908103dc5ad0094e696dc6845**. Проверены текущие DDA/cell/event исходники и renderer call site. Core/code/build/GPU reviewer не изменял и не запускал.

## Вердикт

**LGTM для реализации по указанному контракту. Blocking дефектов дизайна не найдено.** Для разрешённой цепочки native pitch1 `begin → zero or more advance` не найдено Active state, на котором удаляемая checked validation могла бы отказать. Quotient/coordinate отказы остаются возможными и должны идти через неизменённый общий tail.

Разрешение касается только внутреннего неизменённого состояния с доказанным происхождением. Это не разрешение доверять произвольной структуре с `status=Active`. Ожидаемое уменьшение DXIL/PSO complexity не доказано до измерения; прежний аппаратный gate остаётся открытым.

## Проверка каждого удаляемого повтора

| Checked prepare | Доказательство для разрешённого state |
|---|---|
| Raw finite, near≥0, near≤far, moving direction; decoded O/D совпадает с raw (`camera_cell.hlsli:141`–154) | `camera_dda_begin:213`–228 выполняет именно этот decode и проверки, сохраняет результат в state. `advance:287`–326 не меняет raw ray/grid/origin/direction. Индукция по неизменённой цепочке достаточна. |
| Pitch1, positive extents, counts/index/cellLower (`cell:156`–167) | Native wrapper оставляет явную pitch1 проверку. `dda_begin:235`–245 проверяет lower<upper, делимость extent на pitch, count=extent/pitch и bound arithmetic. Для pitch1 counts=extent. Initial index возвращает valid лишь при index<count (`dda:129`–157); cellLower устанавливается `face(index)` (:280–281). Advance проверяет предел перед ±1 и пересчитывает cellLower (:310–319). |
| Exact segment_bound, 1≤segments≤bound (`cell:168`) | Begin использует тот же `1+Σ(count−1)` без overflow (:234–245), ставит segments1 (:283). Advance проверяет segments≥bound до increment (:297–298), затем добавляет1 (:325). Следовательно, unsigned overflow невозможен даже при bound=UINT_MAX. |
| Factory representation относительно **текущей** cell (`cell:121`–134,170–172) | См. отдельный индуктивный аргумент ниже. Достаточно не просто constructor-origin события; нужно показать совпадение одного из текущих six faces/near/far, что выполняется. |
| Near≤Entry<Exit≤Far и valid comparisons (`cell:173`–179) | Begin берёт max(near,grid-entry faces) и min(far,grid-exit faces) exact comparator (:248–268). Нулевой/отрицательный domain исключён до Active (:270–274). `segment_state:184`–197 берёт min(domain_exit,outgoing faces), проверяет Exit>Entry. Advance переносит oldExit→Entry только после oldExit<domain_exit (:291–298,324). Factory operands остаются внутри ранее принятого exact comparator domain; новые near/far comparisons в checked prepare не вводят нового вида арифметики. |
| Closed membership и точные masks (`cell:181`–188) | `dda_segment_state:198`–205 вычисляет обе masks тем же helper; только после valid результатов присваивает masks и Active/segment. Begin и любой успешный advance завершаются именно через segment_state (:284,:326). Повторный deterministic вызов даёт те же masks. |

Индексы остаются безопасны также у предельных int32 grid bounds: unsigned extent=upperBits−lowerBits представляет истинную положительную разность≤UINT_MAX; при допустимом index<count вычисление index+1 не переполняется. `camera_dda_face:75`–80 использует проверенное unsigned смещение; для pitch1 математическая face остаётся внутри исходных int32 bounds.

## Factory proof, который стоит явно сохранить в комментарии

Checked adapter принимает не любое factory-событие, а parameter near/far либо одну из текущих cell faces. Для native пути это следует так:

1. **Initial Entry.** Begin оставляет near или выбранную grid entry face. В первом случае checked принимает parameter напрямую. Во втором выбранная moving grid face находится на Entry; valid membership текущей cell и принадлежность cell grid заставляют эту внешнюю grid face совпасть с одной из текущих cell faces. Поэтому повторный `camera_event_face` использует тот же integer face и те же raw O/D и получает ту же representation.
2. **Initial/последующий Exit.** Segment выбирает текущую outgoing face либо domain_exit. Первая по определению текущая face. Domain_exit — far либо moving outer grid exit face; при совпадении с Exit closed membership снова заставляет outer face быть текущей face. Если domain_exit находится дальше текущей cell, membership/выбор outgoing не позволит вернуть такой Active state.
3. **Advance Entry.** Advance вызывается для oldExit<domain_exit. Значит oldExit пришёл от outgoing face, а не от domain_exit. Все axes с exact tie пересекаются в :301–319. Ось, породившая сохранённую representation oldExit, входит в эти axes; её прежняя outgoing face становится incoming face новой cell. Raw ray и integer face не меняются, representation остаётся допустимой. Не требуется заменить event другим равным rational representation, что важно для witnesses/parity.
4. Stationary axes не порождают face events, но участвуют в обеих membership masks. Описанный пропуск не исключает stationary face/edge/outer-max proof.

Таким образом, текущая проверка factory в public path может сохраниться целиком, а renderer использовать доказанное происхождение без повторной компиляции проверки. Near/far/event comparators работают с теми же принятыми constructor bounds; здесь не появляется произвольных double payload или расширенного EFT domain.

## Неблокирующие уточнения реализации и документации

1. В комментарии `prepare_native` явно написать **индуктивное происхождение**: state=`begin(valid raw, pitch1 grid)` либо `advance(previous state of that same unchanged chain)`. Просто «результат вызова advance» было бы слабее: public advance не является валидатором произвольного входного state. Текущий renderer удовлетворяет сильному варианту, и spec в целом уже запрещает mutation; уточнение предупреждает ошибку будущего caller.
2. У общего endpoint tail оставить то же `camera_cell_empty_segment` initialization. Перенос должен сохранить **все** выходы, включая Invalid/EmptyCoordinate106, Unresolved entry/exit quotient120/121 и coordinate arithmetic122, detail и частично заполненные поля на отказе. Упоминание120–124 в spec не означает разрешения потерять106;123/124 принадлежат последующей map/search части и здесь вообще не меняются.
3. Native проверка `status==Active && reason==segment && pitch==1` допустима. Для actual Active chain reason всегда0. На запрещённом manufactured active state поведение native не является публичным контрактом. Для non-active/pitch7 probes лучше зафиксировать ожидаемые initialized status/reason явно; public checked refusal priority не менять ради совпадения с новым внутренним входом.
4. Обновить комментарий existing prepared helper: он принимает результат checked **или native** prepare, а не только исторического checked имени; оба идут через один validated endpoint tail. Не создавать новый обходной entry прямо в search/map.

Эти уточнения не требуют расширить scope или менять DDA/математику и не блокируют реализацию данного spec.

## Минимальный implementation acceptance

- Checked wrapper оставляет старые checks и их порядок дословно, кроме передачи результата в общий tail. Не превращать mask checks в assert, не удалять public corruption tests.
- Общий tail использует state.entry_faces/exit_faces только после checked сравнения либо native provenance. Порядок quotient, координатной arithmetic, clamp после membership, initialization и final assignments должен совпасть с baseline.
- Renderer native call только внутри существующего child Active loop после node load; child state не мутируется между begin/advance и helper. Parent/child exact seam comparisons и first non-Miss return сохраняются.
- Parity сравнивает явную полную сериализацию prepared-result, включая partial fields/detail на quotient/arithmetic отказах; затем complete Hit/Unresolved/Invalid results/counters/provenance. Не ограничиваться только status или successful hits.
- Обязательны first state, несколько sequential advances, initial grid entry, final domain exit, direction±, near/far interior cuts, ties разных axes с различными representations, stationary face/edge/max, near overlapping event enclosures, subnormal/extreme rays и отказ quotient. Corrupted state остаётся только checked API test.
- До GPU: CPU Release/Debug baseline packets и renderer fixed fixtures, отдельное implementation review, offline DXBC/IR measurement. Hardware повтор только при существенно изменившемся обоснованном кандидате, прежний guard и весь workload. Успех PSO не заменяет Fraction/allpixel gate.

## Прочитанные source hashes

| Файл | SHA256 |
|---|---|
| engine/docs/designs/reviews/s5_camera_native_prepare_spec.md | 61bc122667bb4af39bc7147818935f37fd2261d908103dc5ad0094e696dc6845 |
| engine/shaders/camera_dda.hlsli | b586e8788ccef522183294afa14f058bfc6add148a76e8d7869c02662784673c |
| engine/shaders/camera_cell.hlsli | b0b61af787341255fb77223c0d322c911ad17df24d6aee719088db0f6d946735 |
| engine/shaders/camera_event.hlsli | 539a9e0da5c6d1d651dd4aba6914b0585c17e3109d2dd90e4a3a75634756230b |
| engine/shaders/camera_ray.hlsli | 4959282abe73adc54ac5361c4bfe01b519a1d2e04a599906768e64db1f33e22b |
