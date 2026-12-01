// Заклёпки как параметр коробки (op.studs), а не сорок отдельных шариков.
//   1. Ряд заклёпок реально добавляет материал и не рвёт оболочку.
//   2. Заклёпка радиусом меньше ячейки почти не влияет на форму — численное
//      объяснение, почему gibbon07 «потерял» строку bolts на фартуке.
//   3. Число рядов монотонно меняет объём.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { FIELD_HALF } from '../src/clay.js';

const TO_FIELD = FIELD_HALF;
const MATERIAL = new THREE.MeshBasicMaterial();
const RES = 128;

function build(ops) {
  const field = new SparseBrickField(MATERIAL, { fullResolution: RES });
  field.rebuild(ops, false, RES, 'full');
  return field.bricks[0].field;
}
function volume(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  let v = 0;
  for (let i = 0; i < count; i += 3) {
    const ax = pos.getX(i); const ay = pos.getY(i); const az = pos.getZ(i);
    const bx = pos.getX(i + 1); const by = pos.getY(i + 1); const bz = pos.getZ(i + 1);
    const cx = pos.getX(i + 2); const cy = pos.getY(i + 2); const cz = pos.getZ(i + 2);
    v += (ax * (by * cz - bz * cy) - ay * (bx * cz - bz * cx) + az * (bx * cy - by * cx)) / 6;
  }
  return Math.abs(v) * TO_FIELD ** 3;
}
function openEdges(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  const ids = new Map();
  const vid = (i) => {
    const k = `${pos.getX(i).toFixed(4)},${pos.getY(i).toFixed(4)},${pos.getZ(i).toFixed(4)}`;
    let id = ids.get(k);
    if (id === undefined) { id = ids.size; ids.set(k, id); }
    return id;
  };
  const edges = new Map();
  for (let i = 0; i < count; i += 3) {
    const a = vid(i); const b = vid(i + 1); const c = vid(i + 2);
    for (const [p, q] of [[a, b], [b, c], [c, a]]) {
      const k = p < q ? `${p}|${q}` : `${q}|${p}`;
      edges.set(k, (edges.get(k) || 0) + 1);
    }
  }
  let open = 0;
  for (const v of edges.values()) if (v === 1) open += 1;
  return open;
}
const plate = (studs = null) => ({
  id: 'plate', type: 'box', mode: 'union', sign: 1,
  hardness: 0.9, strengthFactor: 1.05, blend: 0,
  frame: new THREE.Matrix4(),
  size: { w: 0.30, h: 0.18, d: 0.06 }, bevel: 0.006, radius: 0,
  color: '#3a3f41', ...(studs ? { studs } : {}),
});
const results = [];
const check = (name, ok, detail) => {
  results.push(ok);
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
};

const plain = build([plate()]);
const vPlain = volume(plain);
const studded = build([plate({ face: 'z', rows: 5, cols: 6, radius: 0.014 })]);
const vStud = volume(studded);
const gain = (vStud - vPlain) / vPlain;

check('заклёпки добавляют материал', gain > 0.015 && gain < 0.30,
  `объём ${vStud.toFixed(5)} против плиты ${vPlain.toFixed(5)} (+${(gain * 100).toFixed(1)}%)`);
check('оболочка остаётся замкнутой', openEdges(studded) === 0,
  `открытых рёбер ${openEdges(studded)}`);

const tiny = build([plate({ face: 'z', rows: 5, cols: 6, radius: 0.004 })]);
const tinyGain = (volume(tiny) - vPlain) / vPlain;
check('суб-ячеечная заклёпка почти не влияет', tinyGain < gain * 0.4,
  `+${(tinyGain * 100).toFixed(1)}% против +${(gain * 100).toFixed(1)}% у читаемой`);

const few = build([plate({ face: 'z', rows: 2, cols: 6, radius: 0.014 })]);
const many = build([plate({ face: 'z', rows: 7, cols: 6, radius: 0.014 })]);
check('число рядов монотонно', volume(few) < vStud && vStud < volume(many),
  `2: ${volume(few).toFixed(5)} < 5: ${vStud.toFixed(5)} < 7: ${volume(many).toFixed(5)}`);

if (results.every(Boolean)) console.log('STUDS_OK');
else process.exitCode = 1;
