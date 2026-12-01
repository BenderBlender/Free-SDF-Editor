// Решётка как часть ядра коробки (op.slots), а не набор суб-ячеечных брусков.
//   1. Прорези реально удаляют материал: объём падает предсказуемо.
//   2. Оболочка остаётся замкнутой: каждая ребра — свой закрытый объём.
//   3. Прорезь тоньше ячейки не читается ровно так же, как отдельный брусок:
//      это численное объяснение, почему gibbon06/07 «потеряли» вентиляцию.
//   4. Число прорезей меняет объём монотонно.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { FIELD_HALF } from '../src/clay.js';

const TO_FIELD = FIELD_HALF;
const MATERIAL = new THREE.MeshBasicMaterial();
const RES = 128;
const CELL = 2 / RES;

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

const box = (slots = null) => ({
  id: 'vent', type: 'box', mode: 'union', sign: 1,
  hardness: 0.9, strengthFactor: 1.05, blend: 0,
  frame: new THREE.Matrix4(),
  size: { w: 0.36, h: 0.09, d: 0.20 }, bevel: 0.006, radius: 0,
  color: '#59646b', ...(slots ? { slots } : {}),
});

const results = [];
const check = (name, ok, detail) => {
  results.push(ok);
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
};

const plain = build([box()]);
const vPlain = volume(plain);
const vent = build([box({ axis: 'x', count: 3, width: 0.030, depth: 0.70 })]);
const vVent = volume(vent);
const ratio = vVent / vPlain;

check('прорези удаляют материал', ratio < 0.82 && ratio > 0.35,
  `объём ${vVent.toFixed(4)} против сплошной плиты ${vPlain.toFixed(4)} (×${ratio.toFixed(3)})`);
check('рёбра остаются замкнутыми', openEdges(vent) === 0,
  `открытых рёбер ${openEdges(vent)}`);

// Тонкая прорезь 0.008 = 0.5 ячейки: поле её просто не видит.
const thin = build([box({ axis: 'x', count: 3, width: 0.005, depth: 0.70 })]);
const vThin = volume(thin);
const thinDiff = Math.abs(vThin - vPlain) / vPlain;
check('суб-ячеечная прорезь не даёт читаемой формы', thinDiff < (1 - ratio) * 0.5,
  `разница объёма ${(thinDiff * 100).toFixed(1)}% против ${((1 - ratio) * 100).toFixed(1)}% у читаемой прорези`);

const backed = build([box({ axis: 'x', count: 3, width: 0.030, depth: 0.40, backing: '#1e2326' })]);
const vBacked = volume(backed);
check('тёмная подложка даёт утопление, а не сквозную дыру', vBacked > vVent * 1.05 && vBacked < vPlain * 0.95,
  `объём ${vBacked.toFixed(4)} между прорезью ${vVent.toFixed(4)} и плитой ${vPlain.toFixed(4)}`);

const two = build([box({ axis: 'x', count: 2, width: 0.030, depth: 0.70 })]);
const four = build([box({ axis: 'x', count: 4, width: 0.030, depth: 0.70 })]);
check('число прорезей монотонно', volume(two) > vVent && vVent > volume(four),
  `2: ${volume(two).toFixed(4)} > 3: ${vVent.toFixed(4)} > 4: ${volume(four).toFixed(4)}`);

if (results.every(Boolean)) console.log('VENT_OK');
else process.exitCode = 1;
