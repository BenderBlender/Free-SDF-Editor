# S5 camera event — независимое code/fixture review

Дата: 2026-11-24. Ревьюер: `s5_spec_review`.

**Вердикт: LGTM** для замороженного минимального среза `raw binary32 → FaceEvent / ParameterEvent → exact compare`. Блокеров в итоговом коде и корпусе не осталось. Это разрешение перейти к CPU/GPU проверкам; фактическую успешность сборки или аппаратного исполнения данный review не утверждает. Частное, camera adapter, DDA и cell controls в этот gate не входят.

## Численный код

- Decoder сохраняет ±0 побитно; нормальные значения собираются в binary64 по полям, subnormal вычисляются как целая мантисса × точно представленное `2^-149`. Пути через binary32 arithmetic/cast нет. NaN/Inf возвращают `valid=0` и инициализированный ноль.
- Face factory вычисляет точную пару `TwoSum(double(int32 face), -O)`, отвергает оба нулевых D и нормализует знак знаменателя. Parameter factory принимает только raw finite binary32. Контракт не распространяется на вручную подделанные поля `CameraEvent`.
- Общий TwoSum, явный `std::fma`/HLSL `fma` в TwoProduct и порядок восьми residual/product terms согласованы со спецификацией. Ненулевые точные величины кратны `2^-298`, суммарная верхняя граница `2^261` безопасна для binary64. Доказательство не требует точности division: division в рабочем заголовке отсутствует.
- Zero-eliminating grow сохраняет порядок и nonoverlap expansion, не отбрасывает ненулевых компонент. Все восемь ячеек массива и поля результатов инициализируются; проверки capacity стоят перед записью. Равенство определяется пустой expansion. Invalid возвращается отдельным `valid=0`, а не принимается за tie.
- Проверены CPU FP pragmas, HLSL `precise`, подключение shader dependencies, `/fp:strict` стенда, guard и общий GPU resource lock. Обязательное аппаратное подтверждение FP64 остаётся задачей последующего прогона.

## Проверки и независимость oracle

Четыре адресных CPU теста содержательно проверяют raw decode, равные округлённые quotients при разных точных событиях, scaled ties, отрицательные D, invalid/zero и крайние масштабы. Пятый проходит Fraction corpus и antisymmetry. Деление в адресном тесте служит только демонстрацией потери различимости.

Пакет GPU содержит 16 слов: validity/order, оба factory flags, decoder mask, reserved, четыре полных binary64 bit patterns, index и magic. Каждое поле проверяется против независимых expected данных; дополнительно сверяется весь CPU packet. CPU/GPU согласие не заменяет oracle.

Первоначально корпус не содержал обязательных Face D на границах subnormal/normal и отрицательного максимального конечного D. Это было блокером покрытия и исправлено до запуска gate. Также oracle ParameterEvent теперь согласован с factory: неиспользуемые поля descriptor игнорируются.

Итоговый корпус содержит **512 выполнений, 178 различных упорядоченных и 174 неупорядоченных пар**, а не 512 различных пар. Повторы отражены в `coverage.json`; отдельная обратная пара подписана как antisymmetry. Явно присутствуют D `00000001`, `80000001`, `007fffff`, `807fffff`, `00800000`, `80800000`, `ff7fffff`, минимальное произведение `2^-298`, extreme int32/max-origin/±minsub и 16 seeded групп из трёх сравнений.

Дополнительная независимая read-only проверка использовала Python native `struct.unpack('<f')`, затем `Fraction.from_float`, вместо integer decoder генератора. **PASS:** все 512 rational values/valid/order, 2048 decoder bit patterns, точное соответствие JSON/include, обязательные D и число уникальных пар. Реализация C++/HLSL, сборки и GPU ревьюером не запускались. Генератор повторно не запускался; исходники не менялись.

## SHA-256 проверенного состояния

| Файл | SHA-256 |
| --- | --- |
| `engine/shaders/camera_event.hlsli` | `539a9e0da5c6d1d651dd4aba6914b0585c17e3109d2dd90e4a3a75634756230b` |
| `engine/tests/test_camera_event.cpp` | `7c4425dd6ab65788b2238a92d9eb17cead8cc7e6fe8fce040e54daa3d4bf48f9` |
| `engine/bench/camera_event_fixture.h` | `49ec8f21c229cfa9371845509be671bca9351768974eac1b4d0a2e021dd0b4f7` |
| `engine/bench/camera_event_bench.cpp` | `7f0728ae93ec2a0da3f515b19de0112061d4304600f4c6ff2b4d14b1d3073747` |
| `engine/bench/camera_event_cs.hlsl` | `67d47b0c69e889ceb555191e9e0cfa5a4f6d49aa0cc6b04160cb3e6c00c18212` |
| `engine/bench/offline/make_camera_event_cases.py` | `21c5e1a282039e0f7d99fdb6036c4f47cb3bfa4f6faed9ae506d3ac23983f45b` |
| `engine/bench/camera_event_cases.inc` | `08ced7733c7ac8c9697d12e54a6399c2a0fdc72b0f321e1c0026301c021a3910` |
| `engine/bench/results/s5-camera-event/cases.json` | `232c7bfdf82d8b8811f66d61eb385481cb67fb3a4d093b1905678256eff95818` |
| `engine/bench/results/s5-camera-event/coverage.json` | `57532a096f48aaefc427aa8317453b73ec754023b2594d4713f88b2b8ff64b00` |
| `engine/docs/designs/reviews/s5_camera_event_spec.md` | `adb70222b56148bd5e567f0e8b1b41f0e6a37f99a18059ac108c6d0fae935bac` |
