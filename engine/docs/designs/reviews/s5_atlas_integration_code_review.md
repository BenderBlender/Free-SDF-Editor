# S5: независимое ревью интеграции атласа

Дата: 2026-11-24. Reviewer: first_hit_design (автор независимого Fraction/Sturm oracle; host/shader integration написал другой агент).

**Итог: LGTM по исходникам после исправления B1. Открытых блокеров в проверенном ограниченном срезе нет.** Этот допуск не заменяет Release/Debug, аппаратный round-trip, traversal/negative fixtures и offline-проверку сохранённых результатов. Reviewer не запускал сборки или GPU.

## B1 — размер root buffers, исправлено

Исходный shader использовал `atlasInput.GetDimensions` и `fixtureOutput.GetDimensions`, тогда как helper связывает t0/u1 root descriptors через `SetComputeRootShaderResourceView` / `SetComputeRootUnorderedAccessView`. Размер allocation в такой привязке отсутствует; следовательно, получать из неё надёжные bounds для защитных проверок нельзя.

Первоисточник: [Microsoft DirectX Resource Binding, Using Descriptors Directly in the Root Arguments](https://microsoft.github.io/DirectX-Specs/d3d/ResourceBinding.html#using-descriptors-directly-in-the-root-arguments). Спецификация определяет root descriptor как 64-bit GPU virtual address и прямо сообщает: «there is no size parameter in root descriptors». Вывод о непригодности этих GetDimensions для проверки allocation следует из указанного ABI. Дополнительное описание: [Microsoft Learn: Root Signatures Overview](https://learn.microsoft.com/en-us/windows/win32/direct3d12/root-signatures-overview).

Исправление повторно прочитано: последние два uint constants теперь inputBytes/outputWords; host после ограничения размеров устанавливает `input.size()` и `sampleCount+jobCount`, точно соответствующие allocation helper. Shader проверяет диапазоны этих доверенных размеров до buffer Load. `input_record` проверяет целый stride и только затем вычисляет адрес; при размере input≤2 MiB его умножение не переполняется. GetDimensions оставлен только у texture, имеющей полноценный SRV. B1 закрыт.

Владелец стенда сообщил о сохранённом раннем отказе GPU SNORM recovery при успешном raw certificate; это согласуется с найденной ошибкой, но причинность здесь не подменяется самостоятельным аппаратным экспериментом reviewer.

## Проверенные контракты

- **ABI:** DdaRay — 32 bytes: O3,D3,tau,descriptor index. Constants — 20 words/80 bytes; firstLane расположен в слове 8, первые 8 words сохраняют BAKE ABI. AtlasBakeJob — 32 bytes; descriptor — 4 uint. Порядок generated include совпадает с host.
- **Ответ:** 8 uint на ray, low/high double words восстанавливаются побитово; никаких численных float-преобразований. Decoder использует 1 word/lane, trace и traversal — 8. Helper разрешает до 8 words/lane, сохраняет прежние memory/lane/batch caps.
- **Ожидания:** ровно 1178 заранее заданных cases; сравниваются status, ранний prefix length и заданные low16 reasons. Wildcard обычного Hit после замечания reviewer ограничен reasons 1/2. CPU/GPU parity дополнительна к Fraction oracle. Строгое включение outward oracle bounds консервативно: overlap не принимается за доказательство первого корня.
- **Первое событие:** lookup/Load/solver выполняются в порядке DDA. Любой non-Miss сразу возвращается. Правый endpoint резидентной ячейки принимается до lookup следующего missing; negative interior сам по себе не даёт Hit. Coincident преобразуется в [T0,T0]. Missing не увеличивает счётчик загруженных восьмёрок.
- **Raw certificate:** сравнивается весь физический atlas, включая unused sentinel. Все 4096 записей на поле соответствуют одной 15³ lattice; seam-проверка покрывает дубликаты граней/рёбер/вершин. Повторные BAKE для decode, trace, traversal, slot permutation и spacing каждый раз имеют отдельную raw-проверку. Round-trip перебирает все 65535 допустимых кодов и демонстрирует, что SRV не отличает sentinel -32768 от -32767 без raw certificate.
- **Metadata:** lookup принадлежит диапазону field jobs; logical lattice base, slot alignment/bounds и физическое владение сверяются с trusted BAKE job до Texture Load. Отрицательные cases портят отдельную traversal-копию, оставляя BAKE безопасным. Проверены сценарии invalid index/address/alignment/logical base/slot ownership; seam mutation и плохой status имеют отдельные отказы.
- **Синхронизация:** status UAV barrier расположен после BAKE и до sampling; texture transition сам по себе его не заменяет. Outputs/status занимают непересекающиеся диапазоны. Конечный transition в COPY_SOURCE и fence предшествуют readback.
- **Guard:** все разделы проходят run_guarded_bench; используется один переданный budget, каждый dispatch submit учитывается, обязательные паузы сохранены. Лимиты 50 ms/batch, 2000 ms GPU и 15000 ms wall не ослаблены.

## Дополнительный независимый gate

Добавлен только `engine/bench/offline/verify_atlas_results.py`; integration sources, генератор и include reviewer не менял. Пример после сохранения результатов:

```text
python -X utf8 engine/bench/offline/verify_atlas_results.py --results engine/bench/results/s5-atlas-traversal/traversal.json --out engine/bench/results/s5-atlas-traversal/offline_verification.json
```

Verifier переводит опубликованные binary64 обратно в Fraction, проверяет точную ширину Hit, включение первого корня, prefix/status/reason, raw/layout certificate и каждую lane полного trace. Если скобка уже oracle isolation interval, точный Sturm проверяет корень и отсутствие более раннего, вместо неоднозначного overlap. Для Unresolved width Hit не навязывается. Нулевые/неизвестные области проверяются по их отдельному контракту.

Самопроверка: 1178 синтетических ответов oracle и пять намеренных повреждений (не тот root/prefix/reason, широкая скобка, duplicate name) — PASS. Файл `.work/s5-atlas-offline-verifier-selftest.json` явно отмечает `hardware_evidence:false`. Проверка реальных GPU outputs остаётся за следующим запуском.

## Границы допуска и hashes

Trusted host fixture не заменяет validity/generation protocol будущего асинхронного renderer. Геометрия ограничена dyadic DDA, а timings относятся к проверочному FP64-пути. Многократное повторение geometry iterator в debug trace корректно, но его стоимость не является скоростью production renderer. Host требует узкую скобку даже у двух фиксированных CellUnresolved tangency fixtures; это более строгий gate данного корпуса, а не общий контракт Unresolved.

SHA256 проверенных источников:

| Файл | SHA256 |
|---|---|
| atlas_traversal_bench.cpp | 4e654a9c595d7657601de73676b132439266ed6f4099ca11acb3915d6d191c3f |
| atlas_traversal_cs.hlsl | 8e39c99c64386f55df4c8acaede7918eb1edb9bebc08d164bc87f7eed08bad90 |
| atlas_fixture_bake_cs.hlsl | 8f064472493c2d832d1a92eb59f6acccaa67cf2d5b71ab6916f8b8a1c691fa73 |
| atlas_traversal_layout.hlsli | 3851be611070f91b9d91e0ba631f4462272f56bf9f7930b31875d1ac6f77dab4 |
| atlas_texture_readback.cpp | 708a61814c076d1cc0d834a5dca3741c251a4263c6906abe6dd22b07dccf47fa |
| atlas_texture_readback.h | db7d07288672142c26520d79f59c26772a8a93a22313f151fb26361e279e0364 |
| offline/verify_atlas_results.py | da4a26b15886da6e9bd28786f1345a89e6f7dd39bfc9ee0e6ec135c4e22e3846 |
