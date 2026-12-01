// Дописывание против полного реплея на уровне буфера поля: ищем, где именно
// расходятся значения, если расходятся.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { ISO } from '../src/clay.js';

const MATERIAL = new THREE.MeshBasicMaterial();

function makeOps(count) {
  const ops = [];
  for (let i = 0; i < count; i += 1) {
    ops.push({
      type: 'blob',
      mode: 'union',
      center: new THREE.Vector3(),
      radius: 0.18 + (i % 5) * 0.05,
      strengthFactor: 1.05,
      pressure: 0.8,
      frame: new THREE.Matrix4().makeTranslation(-0.35 + (i / 11) * 0.7, 0.05 * Math.sin(i), 0.04 * i),
    });
  }
  return ops;
}

const ops = makeOps(12);
const RES = 48;

// A: полный реплей
const a = new SparseBrickField(MATERIAL, { fullResolution: RES });
a.rebuild(ops, false, RES, 'full');
const fieldA = a.bricks[0].field;
const dataA = Float32Array.from(fieldA.field);
const trisA = fieldA.geometry.drawRange.count / 3;

// B: база + дописывание + печать
const b = new SparseBrickField(MATERIAL, { fullResolution: RES });
const base = 3;
b.rebuild(ops.slice(0, base), false, RES, 'full');
for (let i = base; i < ops.length; i += 1) {
  b.rebuild(ops.slice(0, i + 1), false, RES, 'append');
}
const fieldB = b.bricks[0].field;
const unsealed = Float32Array.from(fieldB.field);
const trisUnsealed = fieldB.geometry.drawRange.count / 3;
b.rebuild(ops, false, RES, 'seal');
const dataB = Float32Array.from(fieldB.field);
const trisB = fieldB.geometry.drawRange.count / 3;

function compare(x, y, label) {
  let diff = 0;
  let max = 0;
  let sum = 0;
  for (let i = 0; i < x.length; i += 1) {
    const d = Math.abs(x[i] - y[i]);
    if (d > 1e-4) diff += 1;
    if (d > max) max = d;
    sum += d;
  }
  console.log(`${label}: разошлось ячеек ${diff} из ${x.length}, max ${max.toFixed(4)}, сумма ${sum.toFixed(1)}`);
  return diff;
}

let maxA = 0;
let maxUnsealed = 0;
for (let i = 0; i < dataA.length; i += 1) {
  if (dataA[i] > maxA) maxA = dataA[i];
  if (unsealed[i] > maxUnsealed) maxUnsealed = unsealed[i];
}
console.log(`треугольники: полный ${trisA}, дописанный ${trisB}, до печати ${trisUnsealed}`);
console.log(`максимум поля: полный ${maxA.toFixed(1)}, дописанный до печати ${maxUnsealed.toFixed(1)} (ISO ${ISO})`);
compare(dataA, dataB, 'поле полный vs дописанный+печать');
compare(dataA, unsealed, 'поле полный vs дописанный без печати');

// Геометрия: сравниваем позиции вершин.
const pa = fieldA.geometry.getAttribute('position').array;
const pb = fieldB.geometry.getAttribute('position').array;
const count = Math.min(fieldA.geometry.drawRange.count, fieldB.geometry.drawRange.count);
let geoDiff = 0;
let geoMax = 0;
for (let i = 0; i < count; i += 1) {
  const d = Math.abs(pa[i] - pb[i]);
  if (d > 1e-4) geoDiff += 1;
  if (d > geoMax) geoMax = d;
}
console.log(`позиции вершин: разошлось ${geoDiff} из ${count}, max ${geoMax.toFixed(5)}`);
