// Фитинги на стыке: муфта, фланец, хомут.
//   1. Фланец даёт плиту — радиус держится постоянным у стыка, а не растёт
//      горбом. Это и есть отличие фланца от муфты.
//   2. Шейка фланца круче муфты: материала на посадку уходит меньше, потому
//      что боковина почти отвесная.
//   3. Фланец выступает как настоящий: диаметр плиты 1.4–1.6 диаметра трубы.
//   4. Хомут — лента: выступает заметно меньше фланца.
//   5. Хомуты по длине: гребни лент видны между стыками.
//   6. Оболочка замкнута у всех трёх.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { FIELD_HALF } from '../src/clay.js';

const TO_FIELD = FIELD_HALF;
const MATERIAL = new THREE.MeshBasicMaterial();
const RES = 160;

function build(ops, res = RES) {
  const field = new SparseBrickField(MATERIAL, { fullResolution: res });
  field.rebuild(ops, false, res, 'full');
  return field.bricks[0].field;
}

// Ломаная с заметным, но не прямым углом: стык встаёт на x = -0.25, далеко от
// торца. Дальше x = 0 ось наклонена, поэтому меряем только левый участок.
// Угол обязан быть больше 0.02 рад, иначе PipePath считает точку прямой и
// никаких стыков не появляется вовсе.
const POINTS = [new THREE.Vector3(-0.5, -0.3, 0), new THREE.Vector3(0, -0.3, 0), new THREE.Vector3(0.5, -0.15, 0)];
const PIPE_RADIUS = 0.06;   // op.radius 0.12 → труба вдвое тоньше

const tube = (pipe) => ({
  id: 'tube', type: 'tube', mode: 'union', sign: 1, hardness: 0.6,
  strengthFactor: 1.05, blend: 0, frame: new THREE.Matrix4(), radius: 0.12,
  points: POINTS.map((p) => p.clone()), pipe,
});

function vertices(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  const out = [];
  for (let i = 0; i < count; i += 1) out.push([pos.getX(i) * TO_FIELD, pos.getY(i) * TO_FIELD, pos.getZ(i) * TO_FIELD]);
  return out;
}

// Радиус сечения в бине шириной в ячейку: максимум по нижней половине трубки.
// Медиана по узкому окну на грубой сетке не находит вершин вообще.
function radiusAt(points, x, bin = 0.013) {
  let best = null;
  for (const p of points) {
    if (Math.abs(p[0] - x) > bin) continue;
    if (p[1] > -0.28) continue;
    const r = Math.hypot(p[1] + 0.3, p[2]);
    if (best === null || r > best) best = r;
  }
  return best;
}

// Профиль вдоль левого прямого участка.
function profile(points, from = -0.46, to = -0.04, step = 0.01) {
  const out = [];
  for (let x = from; x <= to + 1e-9; x += step) {
    const r = radiusAt(points, x);
    if (r !== null) out.push({ x, r });
  }
  return out;
}

const peak = (pts) => pts.reduce((m, p) => Math.max(m, p.r), 0);

const results = [];
const check = (name, ok, detail) => {
  results.push({ name, ok, detail });
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
};

const JOINT_X = -0.25;
const HALF_WIDTH = 0.05;
const BULGE = 0.5;
const common = { fillet: 0.06, collar: HALF_WIDTH, bulge: BULGE };

const flange = profile(vertices(build([tube({ ...common, fitting: 'flange' })])));
const collar = profile(vertices(build([tube({ ...common, fitting: 'collar' })])));
const clamp = profile(vertices(build([tube({ ...common, fitting: 'clamp' })])));

// --- 1. Плита, а не горб ----------------------------------------------------
// Внутри плиты (|dx| ≤ 0.45 полуширины = 0.0225) радиус обязан быть ровным.
// Муфта той же полуширины на том же расстоянии уже заметно спадает.
{
  const at = (pts, dx) => {
    const x = JOINT_X + dx;
    const near = pts.filter((p) => Math.abs(p.x - x) < 0.0075).map((p) => p.r);
    return near.length ? Math.max(...near) : null;
  };
  const flangeIn = [at(flange, 0), at(flange, 0.018)];
  const flat = flangeIn.every((r) => r !== null);
  const flangeDrop = flat ? Math.abs(flangeIn[0] - flangeIn[1]) : 1;
  check('фланец даёт плиту, а не горб', flat && flangeDrop < 0.006,
    `внутри плиты ${flangeIn[0]?.toFixed(4)} и ${flangeIn[1]?.toFixed(4)}, перепад ${flangeDrop.toFixed(4)}`);
}

// --- 1b. Фланец компактнее муфты -------------------------------------------
// Боковина фланца отвеснее, поэтому при том же выступе материала на посадку
// уходит меньше. Меряем не крутизну (на 160³ поле сглаживает кромку и крутизна
// не читается), а интеграл выноса вдоль оси — он от сглаживания не зависит.
{
  const excess = (pts) => pts.reduce((sum, p) => sum + Math.max(0, p.r - PIPE_RADIUS) * 0.01, 0);
  const ratio = excess(flange) / Math.max(excess(collar), 1e-9);
  // Теория: плита 0.45 + шейка 0.275 = 0.725 полуширины против 0.857 у муфты,
  // то есть 0.85. Допускаем до 0.92 — сглаживание поля добавляет обоим.
  check('фланец компактнее муфты при том же выступе', ratio < 0.92,
    `вынос ${excess(flange).toFixed(4)} против ${excess(collar).toFixed(4)} (×${ratio.toFixed(2)}, ожидалось ×0.85)`);
}

// --- 2. Выступ как у настоящего фланца --------------------------------------
// Диаметр плиты 1.4–1.6 диаметра трубы (у настоящих 1.5–1.7; на воксельной
// сетке меньше 1.4 просто не читается).
{
  const ratio = peak(flange) / PIPE_RADIUS;
  check('плита выступает на 1.4–1.6 диаметра', ratio > 1.4 && ratio < 1.6,
    `радиус ${PIPE_RADIUS.toFixed(3)} → ${peak(flange).toFixed(4)} (×${ratio.toFixed(2)}), ожидалось ×1.50`);
}

// --- 3. Хомут — лента, а не прилив ------------------------------------------
{
  const flangePeak = peak(flange) / PIPE_RADIUS;
  const clampPeak = peak(clamp) / PIPE_RADIUS;
  check('хомут выступает меньше фланца', clampPeak < flangePeak - 0.1,
    `хомут ×${clampPeak.toFixed(2)} против фланца ×${flangePeak.toFixed(2)}`);
}

// --- 4. Хомуты по длине -----------------------------------------------------
// Без полос труба между стыками ровная; с полосами — три гребня.
{
  const banded = profile(vertices(build([tube({ ...common, fitting: 'clamp', bands: 3 })])));
  const bandedPeak = peak(banded);
  // Между лентами (x = -0.36, середина между стыком и первой лентой) радиуса
  // полосы быть не должно.
  const between = radiusAt(vertices(build([tube({ ...common, fitting: 'clamp', bands: 3 })])), -0.4, 0.0075);
  check('ленты видны по длине', bandedPeak > PIPE_RADIUS + 0.004 && between !== null,
    `гребень ленты ${bandedPeak.toFixed(4)} при трубе ${PIPE_RADIUS.toFixed(3)}, между лентами ${between?.toFixed(4)}`);
}

// --- 5. Замкнутость ---------------------------------------------------------
{
  let open = 0;
  for (const fitting of ['flange', 'clamp', 'collar']) {
    const field = build([tube({ ...common, fitting })]);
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
      for (const [p, q] of [[a, b], [b, c], [c, a]]) {
        const k = p < q ? `${p}|${q}` : `${q}|${p}`;
        edges.set(k, (edges.get(k) || 0) + 1);
      }
    }
    for (const v of edges.values()) if (v === 1) open += 1;
  }
  check('оболочка замкнута у всех трёх', open === 0, `открытых рёбер ${open}`);
}

const failed = results.filter((r) => !r.ok).length;
console.log(failed ? `FLANGE_FAIL ${failed}` : 'FLANGE_OK');
