// Flatten через настоящий конвейер (SparseBrickField с трансформом кирпича).
// Проверяем три вещи: разброс высот вдоль полосы падает, поверхность ложится
// на плоскость диска, оболочка остаётся замкнутой.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { ISO } from '../src/clay.js';

const MATERIAL = new THREE.MeshBasicMaterial();
const RES = 96;
const HALF = 1.2;

function build(ops) {
  const field = new SparseBrickField(MATERIAL, { fullResolution: RES });
  field.rebuild(ops, false, RES, 'full');
  return field.bricks[0].field;
}

const blob = (y, r) => ({
  type: 'blob', mode: 'union', sign: 1, center: new THREE.Vector3(), radius: r,
  strengthFactor: 1.05, frame: new THREE.Matrix4().makeTranslation(0, y, 0),
});

// Бугристая поверхность: тело плюс бугры, торчащие над сводом. Именно такое
// выравнивает наждачный диск.
const bump = (x, y, r) => ({
  type: 'blob', mode: 'union', sign: 1, center: new THREE.Vector3(), radius: r,
  strengthFactor: 1.05, frame: new THREE.Matrix4().makeTranslation(x, y, 0),
});
const ops = [
  blob(0, 0.4),
  bump(-0.12, 0.3, 0.1), bump(-0.04, 0.32, 0.09), bump(0.06, 0.31, 0.11),
  bump(0.14, 0.29, 0.09), bump(0.0, 0.26, 0.12),
];

// Верхняя граница оболочки вдоль +Y. Индекс -> координата узла: (2*i/N - 1)*HALF.
function topAt(field, x, z) {
  const N = field.size;
  const data = field.field;
  const ix = Math.round(((x / HALF + 1) / 2) * N);
  const iz = Math.round(((z / HALF + 1) / 2) * N);
  let prev = null;
  for (let iy = N - 3; iy >= 1; iy -= 1) {
    const v = data[ix + N * iy + N * N * iz];
    if (prev !== null && prev <= ISO && v > ISO) {
      // v — ячейка материала (iy), prev — воздух над ней (iy+1). Доля от iy
      // вверх: s = (v - ISO) / (v - prev).
      const s = (v - ISO) / (v - prev);
      return ((2 * (iy + s)) / N - 1) * HALF;
    }
    prev = v;
  }
  return null;
}

// Полоса вдоль X при z = 0 — целиком внутри диска.
function survey(field) {
  const out = [];
  for (let i = -5; i <= 5; i += 1) {
    const h = topAt(field, i * 0.02, 0);
    if (h !== null) out.push(h);
  }
  const mean = out.reduce((s, v) => s + v, 0) / out.length;
  const sd = Math.sqrt(out.reduce((s, v) => s + (v - mean) ** 2, 0) / out.length);
  return { n: out.length, top: +Math.max(...out).toFixed(4), mean: +mean.toFixed(4), sd: +sd.toFixed(4) };
}

const before = survey(build(ops));
const planeY = before.top - 0.06;

const q = new THREE.Quaternion().setFromUnitVectors(new THREE.Vector3(0, 0, 1), new THREE.Vector3(0, 1, 0));
const THICK = 0.14;
const disk = (x) => {
  const frame = new THREE.Matrix4().makeRotationFromQuaternion(q);
  frame.setPosition(new THREE.Vector3(x, planeY, 0));
  return {
    type: 'flatten', mode: 'union', sign: 1, center: new THREE.Vector3(),
    radius: 0.26, hardness: 0.6, thickness: THICK, frame,
  };
};
const flattened = [...ops];
for (let i = 0; i < 9; i += 1) flattened.push(disk(-0.14 + i * 0.035));

const after = survey(build(flattened));

console.log('плоскость y =', planeY.toFixed(4), ' толщина', THICK);
console.log('до    ', JSON.stringify(before));
console.log('после ', JSON.stringify(after));
const gain = before.sd / Math.max(after.sd, 1e-6);
const offset = after.mean - planeY;
console.log(`разброс упал в ${gain.toFixed(1)} раза; поверхность на ${offset.toFixed(4)} от плоскости (${(Math.abs(offset) / THICK * 100).toFixed(0)}% толщины)`);

// Оболочка после среза должна остаться замкнутой.
const field = build(flattened);
const g = field.geometry;
const pos = g.getAttribute('position');
const count = Math.min(pos.count, g.drawRange.count);
const ids = new Map();
const vid = (i) => {
  const k = `${pos.getX(i).toFixed(4)},${pos.getY(i).toFixed(4)},${pos.getZ(i).toFixed(4)}`;
  let v = ids.get(k);
  if (v === undefined) { v = ids.size; ids.set(k, v); }
  return v;
};
const edges = new Map();
for (let i = 0; i < count; i += 3) {
  const a = vid(i); const b = vid(i + 1); const c = vid(i + 2);
  for (const [p, r] of [[a, b], [b, c], [c, a]]) {
    const k = p < r ? `${p}|${r}` : `${r}|${p}`;
    edges.set(k, (edges.get(k) || 0) + 1);
  }
}
let open = 0;
for (const v of edges.values()) if (v === 1) open += 1;

const ok = gain > 3 && Math.abs(offset) < THICK * 0.25 && open === 0;
console.log('треугольников', Math.round(count / 3), 'открытых рёбер', open);
console.log(ok ? 'FLATTEN_OK' : 'FLATTEN_FAIL');
