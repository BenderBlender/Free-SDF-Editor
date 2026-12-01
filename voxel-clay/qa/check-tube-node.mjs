// Трубка как сплайн: проверяем то, что обещано художнику.
//   1. Толщина по длине ровная, если профиль ровный (а не «сарделька»).
//   2. Профиль даёт раструбы на концах и однородный стержень в середине.
//   3. Плоский торец — плоскость, а не полусфера.
//   4. Гофра даёт равномерные гребни по всей длине.
//   5. Оболочка остаётся замкнутой.
//
// Мерим по вершинам готового меша: это ровно та поверхность, которую видит
// художник. Интерполяция по ячейкам поля давала смещение в полсетки.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { FIELD_HALF } from '../src/clay.js';

const MATERIAL = new THREE.MeshBasicMaterial();
const RES = 96;

// Вершины марчинг-кубов лежат в масштабе поля, а операции задаются в
// координатах узла: узел шире куба на FIELD_HALF. Без этого множителя трубка
// «на 20% тоньше», чем её задали, — и это не ошибка ядра, а ошибка замера.
const TO_FIELD = FIELD_HALF;

function build(ops, res = RES) {
  const field = new SparseBrickField(MATERIAL, { fullResolution: res });
  field.rebuild(ops, false, res, 'full');
  return field.bricks[0].field;
}

const tube = (extra = {}) => ({
  id: 'tube',
  type: 'tube',
  mode: 'union',
  sign: 1,
  hardness: 0.6,
  strengthFactor: 1.05,
  blend: 0,
  frame: new THREE.Matrix4(),
  radius: 0.12,
  points: [new THREE.Vector3(-0.4, 0, 0), new THREE.Vector3(0, 0, 0), new THREE.Vector3(0.4, 0, 0)],
  ...extra,
});

function vertices(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  const out = [];
  for (let i = 0; i < count; i += 1) {
    out.push([pos.getX(i) * TO_FIELD, pos.getY(i) * TO_FIELD, pos.getZ(i) * TO_FIELD]);
  }
  return out;
}

// Радиус поверхности в сечении x: медиана расстояния вершин от оси.
function radiusAt(points, x) {
  const near = points.filter((p) => Math.abs(p[0] - x) < 0.03).map((p) => Math.hypot(p[1], p[2]));
  if (!near.length) return null;
  near.sort((a, b) => a - b);
  return near[Math.floor(near.length / 2)];
}

// Профиль радиуса вдоль оси: узкие бины, в каждом — самый дальний от оси
// воксель. Медиана по широкому окну усредняет гребень с впадиной, а для
// гофры нужен именно экстремум: художник видит гребни, а не их среднее.
function radiusProfile(points, from, to, bins) {
  const width = (to - from) / bins;
  const out = new Array(bins).fill(null);
  for (const [x, y, z] of points) {
    if (x < from || x > to) continue;
    const i = Math.min(bins - 1, Math.floor((x - from) / width));
    const r = Math.hypot(y, z);
    if (out[i] === null || r > out[i]) out[i] = r;
  }
  return out.filter((v) => v !== null);
}

function maxX(points, filter = () => true) {
  const xs = points.filter(filter).map((p) => p[0]);
  return xs.length ? Math.max(...xs) : null;
}

function openEdges(field) {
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
  return open;
}

const results = [];
const check = (name, ok, detail) => {
  results.push({ name, ok, detail });
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
};

// --- 1. Ровная толщина без профиля (радиус = 0.12 / 2 = 0.060)
const straight = build([tube()]);
const sp = vertices(straight);
const radii = [-0.3, -0.2, -0.1, 0, 0.1, 0.2, 0.3].map((x) => radiusAt(sp, x)).filter((v) => v !== null);
const minR = Math.min(...radii);
const maxR = Math.max(...radii);
check('ровная толщина', maxR - minR < 0.006 && Math.abs((minR + maxR) / 2 - 0.06) < 0.006,
  `радиус ${minR.toFixed(4)}…${maxR.toFixed(4)} при ожидаемых 0.060`);

// --- 2. Профиль: раструбы на концах, ровная середина
const flared = build([tube({
  profile: [{ t: 0, r: 2.0 }, { t: 0.25, r: 1 }, { t: 0.75, r: 1 }, { t: 1, r: 2.0 }],
})]);
const fp = vertices(flared);
const rEndA = radiusAt(fp, -0.36);
const rMid = radiusAt(fp, 0);
const rEndB = radiusAt(fp, 0.36);
check('раструбы по профилю', rEndA > rMid * 1.5 && rEndB > rMid * 1.5,
  `концы ${rEndA?.toFixed(3)} / ${rEndB?.toFixed(3)} против середины ${rMid?.toFixed(3)}`);
const rMidA = radiusAt(fp, -0.12);
const rMidB = radiusAt(fp, 0.12);
check('стержень в середине ровный', Math.abs(rMidA - rMidB) < 0.005,
  `${rMidA?.toFixed(4)} и ${rMidB?.toFixed(4)}`);

// --- 3. Плоский торец: край трубки на оси x = 0.4, а не 0.46
const flat = build([tube({ ends: { a: { cap: 'flat' }, b: { cap: 'flat' } } })]);
const rounded = build([tube()]);
const endFlat = maxX(vertices(flat));
const endRound = maxX(vertices(rounded));
check('плоский торец обрезан плоскостью', Math.abs(endFlat - 0.4) < 0.012 && endRound > endFlat + 0.02,
  `плоский ${endFlat?.toFixed(3)}, скруглённый ${endRound?.toFixed(3)} (ось кончается на 0.400)`);

// Косой срез: торец наклонён, поэтому верх и низ кончаются на разной длине.
const bevel = build([tube({ ends: { a: { cap: 'flat' }, b: { cap: 'flat', angle: 35 } } })]);
const bp = vertices(bevel);
const topEnd = maxX(bp, (p) => p[1] > 0.02);
const bottomEnd = maxX(bp, (p) => p[1] < -0.02);
check('косой срез торца', Math.abs(topEnd - bottomEnd) > 0.02,
  `верх кончается на ${topEnd?.toFixed(3)}, низ на ${bottomEnd?.toFixed(3)}`);

// --- 4. Гофра
// Гребни гофры уже ячейки марчинг-кубов при 96, поэтому здесь считаем поле
// плотнее: иначе замер видит не гофру, а её сглаженную огибающую.
const RIB_COUNT = 7;
const RIB_DEPTH = 0.35;
const ribbed = build([tube({ ribs: { count: RIB_COUNT, depth: RIB_DEPTH } })], 160);
const rp = vertices(ribbed);
const wave = radiusProfile(rp, -0.33, 0.33, 44);
const rMin = Math.min(...wave);
const rMax = Math.max(...wave);
// Ожидание из ядра: радиус умножается на (1 + depth·sin), то есть
// отношение гребень/впадина = (1 + depth) / (1 − depth) ≈ 2.08.
const expectedRatio = (1 + RIB_DEPTH) / (1 - RIB_DEPTH);
check('гофра модулирует радиус', rMax / rMin > expectedRatio * 0.6,
  `гребни ${rMin.toFixed(3)}…${rMax.toFixed(3)}, отношение ${(rMax / rMin).toFixed(2)} при ожидаемом ${expectedRatio.toFixed(2)}`);

// Гребни должны быть регулярными: считаем число пересечений среднего уровня.
const mid = (rMin + rMax) / 2;
let crossings = 0;
for (let i = 1; i < wave.length; i += 1) {
  if ((wave[i - 1] - mid) * (wave[i] - mid) < 0) crossings += 1;
}
check('гребни гофры регулярны', Math.abs(crossings - RIB_COUNT * 2) <= 3,
  `пересечений среднего уровня ${crossings} при ожидаемых ${RIB_COUNT * 2} (по два на гребень)`);

// --- 5. Замкнутость
const open = openEdges(flared);
check('оболочка замкнута', open === 0, `открытых рёбер ${open}`);

const failed = results.filter((r) => !r.ok).length;
console.log(failed ? `TUBE_FAIL ${failed}` : 'TUBE_OK');
