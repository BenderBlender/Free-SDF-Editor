// Вторая часть стенда: реалистичные штампы и стоимость инкрементального пути.
//
// Первый прогон использовал радиус 0.16, а кисть в продукте даёт 0.2–0.42 с
// reach = 1.3r, т.е. в 10–30 раз больше ячеек на операнд. Здесь считаем то же
// самое на настоящих размерах и сразу проверяем гипотезу «поле без reset».
import * as THREE from 'three';
import { ISO, applyOps, createField, finalizeField } from '../src/clay.js';

const MATERIAL = new THREE.MeshBasicMaterial();
const now = () => Number(process.hrtime.bigint()) / 1e6;
const time = (fn, repeats = 1) => { const t0 = now(); for (let i = 0; i < repeats; i += 1) fn(i); return (now() - t0) / repeats; };
const med = (v) => [...v].sort((a, b) => a - b)[Math.floor(v.length / 2)];

// Штрих: цепочка шаров вдоль отрезка, как их пишет перо.
function strokeOps(count, radius) {
  const ops = [];
  for (let i = 0; i < count; i += 1) {
    const t = count === 1 ? 0 : i / (count - 1);
    ops.push({
      type: 'blob',
      mode: 'union',
      center: new THREE.Vector3(),
      radius,
      strengthFactor: 1.05,
      pressure: 0.75,
      frame: new THREE.Matrix4().makeTranslation(-0.3 + t * 0.6, 0, 0),
    });
  }
  return ops;
}

// Сколько ячеек реально трогает один штамп — это и есть «работа», которую
// нельзя убрать никаким представлением.
function cellsPerStamp(radius, resolution) {
  const influence = 1.3;
  const reach = (radius / 2) * influence;
  const rGrid = reach * resolution;
  const side = Math.max(0, Math.ceil(2 * rGrid));
  return side ** 3;
}

const lines = [];
const out = (s = '') => { lines.push(s); console.log(s); };

out('=== 6. Стоимость операндов на реальных радиусах кисти ===');
out('res  radius  ячеек/штамп  apply 1 оп   apply 20 оп   всего(reset+seal+poly+apply20)');
for (const res of [40, 48, 64, 96]) {
  for (const radius of [0.2, 0.3, 0.42]) {
    const field = createField(res, MATERIAL);
    const one = strokeOps(1, radius);
    const many = strokeOps(20, radius);
    const t1 = med(Array.from({ length: 5 }, () => time(() => { field.reset(); applyOps(field, one); })));
    const t20 = med(Array.from({ length: 5 }, () => time(() => { field.reset(); applyOps(field, many); })));
    const full = med(Array.from({ length: 5 }, () => time(() => {
      field.reset(); applyOps(field, many); finalizeField(field); field.update();
    })));
    out(
      `${String(res).padStart(3)}  ${radius.toFixed(2).padStart(6)}  ${String(cellsPerStamp(radius, res)).padStart(11)}  ` +
      `${t1.toFixed(2).padStart(9)}  ${t20.toFixed(2).padStart(11)}  ${full.toFixed(2).padStart(28)}`,
    );
  }
}

out('');
out('=== 7. Поле без reset: накопление штриха в существующий буфер ===');
out('res  radius  полный реплей 20   +1 штамп в буфер   полигонизация   итого live');
for (const res of [40, 48, 64, 96]) {
  for (const radius of [0.3, 0.42]) {
    const field = createField(res, MATERIAL);
    const many = strokeOps(20, radius);
    applyOps(field, many);
    const replay = med(Array.from({ length: 5 }, () => time(() => { field.reset(); applyOps(field, many); })));
    const append = med(Array.from({ length: 9 }, () => time(() => applyOps(field, strokeOps(1, radius)))));
    const poly = med(Array.from({ length: 5 }, () => time(() => field.update())));
    out(
      `${String(res).padStart(3)}  ${radius.toFixed(2).padStart(6)}  ${replay.toFixed(2).padStart(17)}  ` +
      `${append.toFixed(2).padStart(17)}  ${poly.toFixed(2).padStart(15)}  ${(append + poly).toFixed(2).padStart(11)}`,
    );
  }
}

out('');
out('=== 8. Цена математики ядра: pow+sqrt против таблицы ===');
// Тот же штамп, но профиль считается по таблице на 256 отсчётов.
function stampLookup(size, cells, table) {
  const data = new Float32Array(size ** 3);
  const t0 = now();
  for (let n = 0; n < cells; n += 1) {
    const x = (n % 64) / 64;
    const y = ((n >> 6) % 64) / 64;
    const z = ((n >> 12) % 64) / 64;
    const d2 = x * x + y * y + z * z;
    if (d2 >= 1) continue;
    data[n & 0x3fff] = table[(d2 * 255) | 0];
  }
  return now() - t0;
}
function stampMath(size, cells) {
  const data = new Float32Array(size ** 3);
  const t0 = now();
  for (let n = 0; n < cells; n += 1) {
    const x = (n % 64) / 64;
    const y = ((n >> 6) % 64) / 64;
    const z = ((n >> 12) % 64) / 64;
    const d2 = x * x + y * y + z * z;
    if (d2 >= 1) continue;
    data[n & 0x3fff] = Math.pow(1 - d2, 2.2);
  }
  return now() - t0;
}
const table = new Float32Array(256);
for (let i = 0; i < 256; i += 1) table[i] = Math.pow(1 - i / 255, 2.2);
const cells = 64 ** 3;
const mathMs = med(Array.from({ length: 7 }, () => stampMath(64, cells)));
const lutMs = med(Array.from({ length: 7 }, () => stampLookup(64, cells, table)));
out(`Math.pow+sqrt: ${mathMs.toFixed(2)} мс на ${cells} ячеек`);
out(`таблица 256:   ${lutMs.toFixed(2)} мс  → выигрыш ${(mathMs / lutMs).toFixed(2)}x`);

const fs = await import('node:fs/promises');
const outDir = new URL('../../research/field-vs-voxels/', import.meta.url);
await fs.writeFile(new URL('bench-realistic.txt', outDir), lines.join('\n') + '\n', 'utf8');
