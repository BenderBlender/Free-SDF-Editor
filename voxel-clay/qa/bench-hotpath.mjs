// Замер горячего пути одного редактирования.
//
// Задача: понять, из чего складываются 14–19 мс на одно изменение параметра в
// живом приложении (gibbon11, 139 операций, 128³), а не гадать. Печатает
// разбивку по стадиям и суммарное время полного rebuild().
//
//   node qa/bench-hotpath.mjs [resolution] [ops]
import * as THREE from 'three';
import { opBounds, opFingerprint } from '../src/op-bounds.js';
import { SdfEngine } from '../src/sdf-engine.js';
import { BrickMesher } from '../src/brick-mesher.js';
import { BrickGrid } from '../src/brick-cache.js';
import { SparseBrickField } from '../src/sparse-field.js';

const RES = Number(process.argv[2] || 128);
const COUNT = Number(process.argv[3] || 139);

const frameAt = (pos, rot = [0, 0, 0], scale = 1) => {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rot[0], rot[1], rot[2], 'YXZ'));
  m.compose(new THREE.Vector3(...pos), q, new THREE.Vector3(scale, scale, scale));
  return m;
};

// Профиль, похожий на мех-гиббона: много мелких коробок, несколько трубок,
// немного шаров. Размеры и разброс те же, что в роботе, чтобы числа были
// сопоставимы с живым приложением.
function buildOps(count) {
  const ops = [];
  let seed = 12345;
  const rnd = () => {
    seed = (seed * 1103515245 + 12345) & 0x7fffffff;
    return seed / 0x7fffffff;
  };
  for (let i = 0; i < count; i += 1) {
    const pos = [(rnd() - 0.5) * 1.2, (rnd() - 0.5) * 1.6, (rnd() - 0.5) * 1.2];
    const rot = [rnd() * 3, rnd() * 3, rnd() * 3];
    const kind = i % 11 === 0 ? 'ball' : i % 17 === 0 ? 'tube' : 'box';
    const base = {
      id: `op${i}`,
      name: `op${i}`,
      mode: 'union',
      sign: 1,
      hardness: 0.9,
      strengthFactor: 1.05,
      blend: 6,
      frame: frameAt(pos, rot),
      color: '#59646b',
    };
    if (kind === 'blob') {
      ops.push({ ...base, type: 'blob', radius: 0.06 + rnd() * 0.12, center: new THREE.Vector3() });
    } else if (kind === 'tube') {
      ops.push({
        ...base,
        type: 'tube',
        radius: 0.03 + rnd() * 0.02,
        points: [new THREE.Vector3(0, -0.12, 0), new THREE.Vector3(0, 0, 0.06), new THREE.Vector3(0, 0.12, 0)],
      });
    } else {
      ops.push({
        ...base,
        type: 'box',
        radius: 0,
        bevel: 0.008,
        size: { w: 0.03 + rnd() * 0.12, h: 0.02 + rnd() * 0.09, d: 0.02 + rnd() * 0.06 },
      });
    }
  }
  return ops;
}

function time(label, fn, repeats = 5) {
  fn();
  const samples = [];
  for (let i = 0; i < repeats; i += 1) {
    const started = performance.now();
    fn();
    samples.push(performance.now() - started);
  }
  samples.sort((a, b) => a - b);
  const median = samples[samples.length >> 1];
  const best = samples[0];
  console.log(`${label.padEnd(38)} median ${median.toFixed(2).padStart(7)} ms   best ${best.toFixed(2).padStart(7)} ms`);
  return median;
}

const ops = buildOps(COUNT);
const material = new THREE.MeshBasicMaterial();
const field = new SparseBrickField(material, { bricksPerAxis: 2, brickResolution: 32, fullResolution: RES });

console.log(`=== горячий путь @ ${RES}^3, ${COUNT} операций ===`);

// Первая сборка: полный реплей + сетка.
const coldStarted = performance.now();
field.rebuild(ops, false, RES, 'full');
const cold = performance.now() - coldStarted;
const brick = field.bricks[0];
const grid = brick.mesher.grid;
console.log(`первая сборка (полный реплей)      ${cold.toFixed(2)} ms, ${brick.mesher.stats.triangles} треугольников, ${grid.bricksPerAxis}³ кирпичей`);

// --- Разбивка стадий -------------------------------------------------------
time('opFingerprint x ops', () => {
  for (const op of ops) opFingerprint(op);
});

time('opBounds x ops', () => {
  for (const op of ops) opBounds(op);
});

const engine = field.engine;
time('engine.setOps', () => engine.setOps(ops, RES), 5);

const box = new THREE.Box3(
  new THREE.Vector3(-0.2, -0.2, -0.2),
  new THREE.Vector3(0.2, 0.2, 0.2),
);
engine.rebuildRegion(field.bricks[0].field, box, { sealed: true });
time('engine.rebuildRegion (тёплый кэш)', () => engine.rebuildRegion(field.bricks[0].field, box, { sealed: true }), 5);

const bricks = [];
{
  const range = grid.rangeForBox(box, {});
  for (let bz = range.minZ; bz <= range.maxZ; bz += 1) {
    for (let by = range.minY; by <= range.maxY; by += 1) {
      for (let bx = range.minX; bx <= range.maxX; bx += 1) bricks.push({ bx, by, bz });
    }
  }
}
console.log(`кирпичей в области                 ${bricks.length}`);
brick.mesher.rebuildBricks(bricks);
time('mesher.rebuildBricks + merge', () => brick.mesher.rebuildBricks(bricks), 5);

time('mesher.merge (без полигонизации)', () => brick.mesher.merge(), 5);

// --- Реальный сценарий: правка одного параметра -----------------------------
let n = 0;
const edit = () => {
  n += 1;
  // Меняем радиус одной кисти — ровно то, что делает перетаскивание ползунка.
  const target = ops[5];
  target.radius = 0.08 + (n % 7) * 0.004;
  const started = performance.now();
  field.rebuild(ops, false, RES, 'full');
  return performance.now() - started;
};

console.log('');
const editMs = [];
for (let i = 0; i < 9; i += 1) editMs.push(edit());
const sorted = editMs.slice(2).sort((a, b) => a - b);
console.log(`правка параметра (dirty path)      median ${sorted[sorted.length >> 1].toFixed(2)} ms   best ${sorted[0].toFixed(2)} ms   худшее ${Math.max(...editMs).toFixed(2)} ms`);
console.log(`пути пересборки                    ${JSON.stringify(field.stats)}`);
console.log(`движок                             ${JSON.stringify(engine.brickStats().atlas)}`);
