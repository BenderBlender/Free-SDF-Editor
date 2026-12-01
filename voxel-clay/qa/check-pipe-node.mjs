// Труба: прямой путь с отводами и муфтами.
//   1. Угол 90° даёт отвод заданного радиуса, а не банан.
//   2. Прямые участки остаются прямыми (это главное отличие от сплайна).
//   3. Муфты дают утолщение на стыке и не трогают середину прямой.
//   4. Оболочка замкнута.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { FIELD_HALF, PipePath } from '../src/clay.js';

const TO_FIELD = FIELD_HALF;
const MATERIAL = new THREE.MeshBasicMaterial();

function build(ops, res = 128) {
  const field = new SparseBrickField(MATERIAL, { fullResolution: res });
  field.rebuild(ops, false, res, 'full');
  return field.bricks[0].field;
}

const tube = (extra = {}) => ({
  id: 'tube', type: 'tube', mode: 'union', sign: 1, hardness: 0.6,
  strengthFactor: 1.05, blend: 0, frame: new THREE.Matrix4(), radius: 0.12,
  points: [new THREE.Vector3(-0.5, -0.3, 0), new THREE.Vector3(-0.1, -0.3, 0), new THREE.Vector3(-0.1, 0.2, 0)],
  ...extra,
});

function vertices(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  const out = [];
  for (let i = 0; i < count; i += 1) out.push([pos.getX(i) * TO_FIELD, pos.getY(i) * TO_FIELD, pos.getZ(i) * TO_FIELD]);
  return out;
}

const results = [];
const check = (name, ok, detail) => {
  results.push({ name, ok, detail });
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
};

// --- 1. Геометрия пути: отвод 90° заданного радиуса -------------------------
// Точки: идём по -x, поворот на +y. Угол в (-0.1, -0.3). Отвод R = 0.08.
{
  const pts = [new THREE.Vector3(-0.5, -0.3, 0), new THREE.Vector3(-0.1, -0.3, 0), new THREE.Vector3(-0.1, 0.2, 0)];
  const path = new PipePath(pts, 0.08);
  // Касательные точки: (-0.18,-0.3) и (-0.1,-0.22). Проверяем, что дуга идёт
  // вокруг центра (-0.18,-0.22) на расстоянии R.
  const centre = new THREE.Vector3(-0.18, -0.22, 0);
  let maxErr = 0;
  let arcSeen = 0;
  for (let i = 0; i <= 200; i += 1) {
    const p = path.getPoint(i / 200);
    const d = p.distanceTo(centre);
    // Точки на дуге лежат в четверти между касательными.
    if (p.x > -0.185 && p.y > -0.305 && p.x < -0.095 && p.y < -0.215) {
      arcSeen += 1;
      maxErr = Math.max(maxErr, Math.abs(d - 0.08));
    }
  }
  check('отвод 90° — дуга заданного радиуса', arcSeen > 4 && maxErr < 0.004,
    `точек на дуге ${arcSeen}, отклонение от R=0.080 не больше ${maxErr.toFixed(4)}`);
}

// --- 2. Прямые участки прямые ----------------------------------------------
// Сплайн на трёх точках уводит «прямую» в сторону. Труба обязана держать линию.
// Меряем только вне зоны отвода: внутри дуги путь и обязан сойти с угла.
{
  const pts = [new THREE.Vector3(-0.5, -0.3, 0), new THREE.Vector3(-0.1, -0.3, 0), new THREE.Vector3(-0.1, 0.2, 0)];
  const path = new PipePath(pts, 0.08);
  const spline = new THREE.CatmullRomCurve3(pts, false, 'centripetal', 0.5);
  const dev = (q) => Math.min(Math.abs(q.y + 0.3), Math.abs(q.x + 0.1));
  const onStraight = (q) => q.x < -0.185 || q.y > -0.215;
  let pipeDev = 0;
  let splineDev = 0;
  for (let i = 0; i <= 300; i += 1) {
    const t = i / 300;
    const p = path.getPoint(t);
    const s = spline.getPoint(t);
    if (onStraight(p)) pipeDev = Math.max(pipeDev, dev(p));
    if (onStraight(s)) splineDev = Math.max(splineDev, dev(s));
  }
  check('прямые участки остаются прямыми', pipeDev < 0.001 && splineDev > 0.005,
    `отклонение от линии ${pipeDev.toFixed(4)} у трубы против ${splineDev.toFixed(4)} у сплайна`);
}

// --- 3. Муфты на стыке ------------------------------------------------------
{
  const plain = build([tube({ pipe: { fillet: 0.08, collar: 0.001, bulge: 0 } })]);
  const collared = build([tube({ pipe: { fillet: 0.08, collar: 0.03, bulge: 0.4 } })]);
  const pp = vertices(plain);
  const pc = vertices(collared);
  // Радиус сечения вдоль нижней прямой (y = -0.3): максимум по бину шириной в
  // ячейку. Медиана по узкому окну на грубой сетке просто не находит вершин.
  const radiusAt = (points, x) => {
    const near = points
      .filter((p) => Math.abs(p[0] - x) < 0.012 && p[1] < -0.28)
      .map((p) => Math.hypot(p[1] + 0.3, p[2]));
    return near.length ? Math.max(...near) : null;
  };
  // Касательная точка A у угла (-0.1,-0.3) — это x = -0.18. Середина прямой — x = -0.34.
  const jointPlain = radiusAt(pp, -0.18);
  const jointCollar = radiusAt(pc, -0.18);
  const midPlain = radiusAt(pp, -0.34);
  const midCollar = radiusAt(pc, -0.34);
  const ratio = jointCollar / Math.max(jointPlain, 1e-6);
  const midDrift = Math.abs(midCollar - midPlain);
  check('муфта утолщает стык', jointCollar !== null && ratio > 1.2 && ratio < 1.7,
    `на стыке ${jointPlain?.toFixed(4)} → ${jointCollar?.toFixed(4)} (×${ratio.toFixed(2)}), ожидалось ×1.40`);
  check('муфта не трогает середину прямой', midDrift < 0.004,
    `середина ${midPlain?.toFixed(4)} → ${midCollar?.toFixed(4)}`);
}

// --- 4. Замкнутость ---------------------------------------------------------
{
  const field = build([tube({ pipe: { fillet: 0.08, collar: 0.03, bulge: 0.4 } })]);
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
  let open = 0;
  for (const v of edges.values()) if (v === 1) open += 1;
  check('оболочка замкнута', open === 0, `открытых рёбер ${open}`);
}

const failed = results.filter((r) => !r.ok).length;
console.log(failed ? `PIPE_FAIL ${failed}` : 'PIPE_OK');
