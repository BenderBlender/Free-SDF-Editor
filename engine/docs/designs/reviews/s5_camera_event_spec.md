# S5: точные события граней для общей камеры

2026-11-24. **Минимальный frozen draft для независимого review перед реализацией.** Это первый подшаг общего camera-ray adapter; quotient, DDA, controls и сам кадр не входят в данный header. Следующий срез подключает эти события к исходному camera ray и реальному resident atlas, затем выдаёт matcap/depth.

## Вход и представление

Shared C++/HLSL header принимает raw uint32 IEEE binary32 bits. Decoder возвращает `{double value; uint valid}`: exponent=255 отклоняется; mantissa/exponent восстанавливаются целочисленно непосредственно в double. Normal: `sign*(mantissa|0x800000)*2^(exponent-150)`; subnormal: `sign*mantissa*2^-149`. Нельзя сначала выполнить asfloat, float arithmetic или comparison, которые могут обнулить subnormal. ±0 допустимы и численно равны.

`CameraEvent` хранит `{double numerator_hi, numerator_lo, denominator; uint valid}` и обозначает **точное** рациональное число `(numerator_hi+numerator_lo)/denominator`, а не округлённое время. denominator строго положителен. Поля создаются только проверенными constructors; compare не принимает произвольные user-supplied double tuples. Нулевой/invalid event не означает отсутствие пересечения.

- `face_event(int32 face, uint origin_bits, uint direction_bits)`: finite O,D, D≠±0. Получить exact difference expansion `(hi,lo)=TwoSum(double(face),-O)`. При D<0 точно изменить знаки hi/lo; denominator=abs(D). Int32 face точно представим в double. NaN/Inf/D0 → valid=0, остальные поля детерминированно0.
- `parameter_event(uint parameter_bits)`: любой finite raw binary32 t, включая отрицательный и ±0; `(hi,lo,den)=(t,0,1)`. Near/far positivity и ordering проверяет будущий ray caller. Не принимать произвольный double parameter под этим контрактом.

## Exact compare без division

`compare_events(a,b)` возвращает `{valid; order}`, order∈{−1,0,+1}. Invalid input → valid=0/order=0. valid=1/order=0 означает доказанное математическое равенство; invalid нельзя интерпретировать как tie.

Для положительных denominators знак разности равен знаку

`a.hi*b.den + a.lo*b.den − b.hi*a.den − b.lo*a.den`.

Каждый из четырёх products вычислить как `p=x*y; residual=fma(x,y,-p)`; p+residual точны. Полученные восемь signed components сложить grow-expansion-zero-elimination с общей TwoSum, **не FastTwoSum без проверки величин**. Начать пустой expansion; для каждого scalar пройти текущие components от младшего к старшему, добавить остатки TwoSum в новый массив, затем итоговый sum. Нулевые остатки исключать. Capacity —8 doubles; overflow capacity или нечисловой intermediate → явный invalid comparison, без усечения/приближённого tie. Знак последнего ненулевого component есть точный order; пустой expansion означает equality. Операции и промежуточные values `precise`, C++ без contraction/reassociation; FMA вызывается явно. Shared code не требует Int64 GPU arithmetic.

## Численное обоснование

Finite binary32 — целое кратное2^-149 с модулем<2^128. Int32 face — целое с модулем≤2^31. TwoSum face−O точен; оба компонента его expansion кратны2^-149, их модули<2^129. Denominator — положительный binary32 или1. Все ненулевые exact products имеют quantum≥2^-298 и модуль<2^258; промежуточные суммы восьми components ограничены2^261. Это далеко от double overflow и underflow, поэтому TwoProduct/FMA остатки представимы точно и TwoSum сохраняет exact expansion. Этот proof **не распространяется автоматически на q*D для произвольного binary64 quotient**; такого API здесь нет.

FP64 support проверяется прежним device preflight и реальным shader pipeline. Primary arithmetic contract: [Microsoft double rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/floating-point-rules) (IEEE754R, без FTZ) и [HLSL fma](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-fma). Никаких допусков сравнения или epsilon ties.

## Обязательная проверка перед использованием в DDA

Независимый Python Fraction строит события непосредственно из integer face и raw32 O/D, не из expansion. Проверить signs для negative/positive events, ±0 parameters, smallest/largest subnormal, min normal, max finite, tiny D обоих знаков, int32 extrema, exact ties разных осей/масштабов, почти совпадающие события, antisymmetry/transitivity. NaN/Inf и D±0 должны отказать. Проверять CPU/GPU order+valid и полное сохранение subnormal decoder values, а не совпадение приближённых quotients.

Подготовительный CPU эксперимент `.work/check_camera_event_expansion.py`:5000 произвольных пар,5000 identity ties,16 scaled ties прошли Fraction equality/sign check; FMA residual эмулировался Fraction с проверкой представимости. Результат `.work/s5-camera-event-expansion-check.json`. Это proof-support, **не** hardware acceptance.

После review: реализовать маленький shared header, CPU test и bounded GPU fixture под прежним bench_guard. Затем сразу двигаться к exact boundary selection общего brick/cell DDA; quotient enclosure и interval controls получат отдельный review. Предикат сам по себе не считается готовым generic traversal или renderer.
