# S5 camera events — независимое ревью численного фундамента

24.11.2026. **LGTM. Блокеров для реализации минимального event header нет.**
Область: raw binary32 decoder, FaceEvent, ParameterEvent(raw32) и точное
сравнение. Quotient, общий DDA, interval controls и camera renderer не принимаются.

Проверенный frozen `s5_camera_event_spec.md`, SHA256:
`adb70222b56148bd5e567f0e8b1b41f0e6a37f99a18059ac108c6d0fae935bac`.

## Представление и математический порядок

Восстановление mantissa/exponent непосредственно в double точно для любого
finite binary32: significand содержит не более 24 bits, а показатель находится
в безопасном для binary64 диапазоне. Exponent=255 отклоняется до вычислений;
±0 равны численно, positive/negative subnormal не проходят через float arithmetic.

Int32 face представим точно. General TwoSum для face−O сохраняет оба компонента
точного числителя. Нормализация отрицательного D меняет знаки числителя и
denominator без округления; D±0 исключён. ParameterEvent имеет raw32-only вход
и denominator=1; проверка near/far semantics обоснованно оставлена будущему caller.

При положительных denominators знак cross difference совпадает с порядком
рациональных событий. Поэтому четыре products и их четыре FMA residuals
достаточны; деление и сравнение приближённых времён не нужны. Invalid/valid
разделены явно: order=0 при valid=0 не является доказанным tie.

## Exact expansion и диапазон

Каждый компонент числителя кратен 2^-149; denominator — finite binary32 либо 1.
Products и все ненулевые error terms лежат на решётке 2^-298. Результат
округления остаётся на ней: если ULP мельче этой решётки, соответствующее значение
представимо точно; иначе ULP само кратно её шагу. Это сохраняется при TwoSum
и последующем сложении expansion. Поэтому ненулевой остаток не приближается
к underflow binary64. Консервативная граница 2^261 для суммы компонент также
оставляет большой запас до overflow; служебные разности TwoSum безопасны.

FMA residual точен при этих условиях, а grow-expansion с **полной TwoSum**
сохраняет упорядоченный неперекрывающийся expansion. Именно этот invariant,
а не произвольный порядок восьми чисел, разрешает брать знак старшего ненулевого
component. Начало с пустого expansion и последовательное добавление восьми
scalars требует не более восьми мест. Zero elimination и обработка полностью
нулевой суммы должны исключать ложный tie из-за завершающего нулевого элемента.
FastTwoSum без условия на модули здесь недопустим.

Проверены указанные первичные источники Microsoft:
[double floating-point rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/floating-point-rules#64-bit-double-precision-floating-point-rules)
задают IEEE754R/no-FTZ для double; [HLSL fma](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-fma)
описывает double fused operation. Это не освобождает реализацию от strict
CPU/HLSL compilation, запрета reassociation/contraction отдельных TwoSum операций,
FP64 device preflight и проверки настоящего pipeline.

## Граница допуска и будущая проверка

Первоначальный риск quotient устранён исключением его из этого header.
Произвольный binary64 q имеет другой диапазон products/residuals; текущие bounds
не разрешают автоматически q·D или enclosure на основе native division.
Это остаётся отдельным численным контрактом.

Прочитаны подготовительный Python experiment и сохранённый PASS: 5000 random
pairs, 5000 identity ties, 16 scaled ties. Они проверяют exact sum/sign и
представимость эмулированного FMA residual для **уже построенных expansions**.
Это полезная поддержка, но она не заменяет обязательный независимый oracle
непосредственно из integer face и исходных raw O/D/parameter bits.

В реализации проверить этот oracle для всех boundary classes, max finite,
int32 extrema, smallest subnormal и почти совпадающих событий, включая случаи,
где rounded quotients совпадают, но точный порядок различен. Antisymmetry,
transitivity, exact scaled ties и Invalid/D0 должны проверять оба поля valid/order.
Для допустимых factory events защитный invalid из overflow/capacity является
провалом fixture, а не разрешённой заменой результата.

Reviewer не изменял core code и не запускал численный эксперимент, сборку или GPU. LGTM
разрешает реализацию этого фундамента; correctness аппаратного кода ещё не заявлена.
