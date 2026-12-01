# Независимое ревью concept-scene fixture и стенда

Дата: 2026-11-24. Reviewer: `/root/s5_cell_solver`. Проверка по исходникам и уже сохранённым артефактам; reviewer не запускал сборку или GPU и не менял исходники.

**Вердикт: LGTM после исправления P1 provenance.** Исправление и обязательный consumer gate по `run-status.json` повторно проверены по исходникам. Открытых блокирующих дефектов в указанной области не найдено.

## Область

Проверены `engine/bench/concept_scene.h/.cpp`, `concept_scene_bench.cpp`, `atlas_texture_readback.h/.cpp`, `engine/tests/atlas_dispatch_contract_test.cpp`. Дополнительно просмотрены контракт `ResidentRenderScene::certify`, primitive dispatch, GPU guard и потребитель raw `engine/bench/offline/visual_concept_scene.py`, поскольку происхождение визуального отчёта входит в проверяемый результат.

Это benchmark fixture реального S4 atlas: 1536 bricks, h=1 мм, три уровня 161/744/2632 edits. Общий camera renderer, incremental dirty loop и критерии G1/G2 в этом ревью не требуются и не считаются выполненными.

## Найденный дефект и исправление

**P1 — повторное использование `--dump DIR` смешивало новые scene metadata со старым GPU raw/PASS.** После успешного GPU запуска повторный `--cpu-only --moved` или `--cpu-field --moved` в той же папке переписывал `scene.json`, но сохранял прежние `atlas.i16` и `gpu-status.json`. Потребитель `--source auto` выбирал старый GPU atlas и выдавал его за текущую moved-сцену. Исключение до входа в GPU guard также сохраняло прежний PASS.

Root исправил жизненный цикл: перед подготовкой записывается новый `run_id` с фазой `preparing`, удаляются только известные генерируемые raw/status/manifest файлы; новый ID записывается в manifest и CPU/GPU status. Consumer требует совпадения ID и успешный status. После CPU-only предыдущего GPU raw не остаётся. Изменение проверено по исходникам.

Дополнительно исправлен путь прерывания до cleanup: `_phase` сравнивает ID manifest с `run-status.json` и принимает только завершённый run. `_candidate` требует `gpu_complete` для GPU и `cpu_complete` для CPU. Таким образом, ошибка удаления Windows-файла или остановка сразу после записи `preparing` не позволяет потребителю принять старую взаимно согласованную тройку scene/raw/status. Фаза `preparing`/`failed` не является успешным результатом нового запуска. В consumer self-test добавлены отрицательные случаи `interrupted_preparing`, `run_id_mismatch`, `sentinel`, `duplicate_slot`; reviewer прочитал проверки, но не запускал их.

Отдельно root исправил семантическую пробу `service_pull_tab_center`: при `--moved` она сдвигается вместе с ручкой на 3 мм. Прежняя точка попадала на грань перемещённого Box, а проверка требовала строго отрицательного значения. Остальные четыре мировые пробы сохраняют координаты. Сдвиг edits выполняется до построения `BrickProgram`, поэтому selected programs не устаревают.

## Проверенные свойства

- Параметры всех 14 native primitive IDs согласованы с `sdf_dispatch.hlsli`: размеры Box и высоты передаются полными; формы с локальной осью Y/Z ориентированы соответственно. Кватернионы произвольных поворотов строятся вокруг единичных осей; точные четвертьобороты задаются signed permutation. Вложенные Begin/End сохраняют порядок CSG и не уплощаются. Во всех трёх сохранённых manifests есть IDs 0–13.
- Fixture содержит реальные разнесённые модули, полости, Union/Difference/Intersect, Smooth/Chamfer и ряд толщин 0.5/1/2/3 мм. Тонкая stress-детализация не заявлена гарантированно сохранённой при h=1. Шесть камер конечны и невырождены. Сцена и порядок генерации детерминированы.
- Перестановка `(37*j+17)%1536` взаимно однозначна. World lattice использует pitch=7, physical atlas — side=8. В manifest/CSV записаны реальные logical bricks и physical slots. Не обнаружено смешения logical index и physical offset.
- CPU preflight содержит 243 sampled full/selected сравнения и 5 семантических проб. Отдельно GPU source check проверяет один реальный узел каждого brick и восемь углов каждого 19-го brick: всего 2184 сравнений. Это sampled source agreement, а не побитовая сверка всего atlas с полным CPU полем.
- GPU source tolerance равен `1e-4 + band/65534` мм: допуск CPU/GPU вычисления плюс половина шага R16_SNORM. 32 hardware sampler probes сверяются с трилинейной интерполяцией прочитанных raw-кодов, tolerance `2e-5` мм; четвертные координаты не требуют предположения о произвольной точности sampler weights. NaN/Inf не проходят условия `error <= tolerance`.
- До source checks выполняется полный `ResidentRenderScene::certify`: все occupied raw-коды, sentinel, размещение и равенство всех дублированных мировых узлов, включая общие рёбра/вершины. Для fixture получается 333900 сравнений. Ни статус BAKE, ни unwritten sentinel не трактуются как пустое пространство. Summary классы выводятся только из сертифицированного raw.
- Optional CPU field использует отдельные `cpu-atlas.i16`/`cpu-field.json` и явно назван `native CPU eval_selected`. Он не заменяет GPU pass. GPU времена отдельно от CPU preparation и offline визуализации; `measured_repeats=1` честно обозначает единичный замер.
- Новый input cap 4 MiB проверяется до device creation. Raw texture и aligned copy footprint сохраняют cap 2 MiB; для atlas 128×96×64 требуется 1572864 байта. Лимит output 64 MiB и hardware guard не расширены. Проверки произведений размеров не допускают переполнение до проверки cap.
- Контрактный тест проверяет 14 predevice сценариев, включая `2 MiB+1`, ровно `4 MiB`, `4 MiB+1`. В допустимых input случаях намеренно неверный dispatch завершает тест до device creation. Dummy shader не может случайно стать настоящим GPU dispatch при сохранении текущего порядка проверок.
- В helper сохранены отдельный UAV barrier статусов, переход atlas к SRV/readback, проверка каждого job status и удаление row padding при копировании raw. Неизвестный или незаписанный status приводит к ошибке, а не успешному readback.

## Прочитанные результаты

Снимок артефактов root в `engine/bench/results/concept-scene/`, уже после введения run IDs:

| Сцена | Edits | Packed bytes | CPU checks / max error | BAKE, мс | GPU max error, мм |
|---|---:|---:|---|---:|---:|
| Blockout | 161 | 1532652 | 248 / 0 | 0.192512 | 1.404369e-5 |
| Detailed | 744 | 1950516 | 248 / 0 | 0.265216 | 1.406603e-5 |
| Stress | 2632 | 3014500 | 248 / 0 | 0.450560 | 1.404369e-5 |
| Detailed moved | 744 | 1950276 | 248 / 0 | 0.265216 | 1.406603e-5 |

У каждой строки GPU status `pass=true`, `measured_repeats=1`, совпадающий `run_id`, 333900 seam comparisons; run phase `gpu_complete`. Эти результаты подтверждают fixture и один BAKE, а не кадровую скорость приложения или достижение 1440p/4K. Reviewer их прочитал, но не повторял.

Перед публикацией root проверяет runtime-регрессию: повторный moved CPU-only запуск в прежнюю GPU-папку не оставляет GPU evidence, а consumer self-test отклоняет четыре перечисленных повреждения. Последнюю регрессию можно проверить на копии dataset без нового GPU запуска. Это проверка принятого исправления; повторять аппаратные прогоны ради неё не требуется.

Неблокирующее уточнение consumer: timing для HTML лучше брать из уже проверенного `st["status"]` выбранного источника. Повторное чтение произвольного orphan `gpu-status.json` без соответствующего raw может показать чужие цифры рядом с корректным CPU полем. При штатном запуске новый cleanup удаляет такие старые status файлы; замечание касается дополнительной строгости потребителя, не достоверности прочитанных GPU результатов.
