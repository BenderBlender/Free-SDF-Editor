// Стенд: амплитудное поле (текущий путь) против настоящих вокселей.
//
// Вопрос, который проверяем: правда ли SDF/амплитудное поле — узкое место, и
// станет ли быстрее, если перейти на воксельную сетку плотности.
// Мерить надо не «поле vs воксели» в вакууме, а четыре разные вещи:
//   1) из чего состоит полная пересборка узла (reset / операнды / уплотнение /
//      полигонизация) — что именно стоит 18–130 мс;
//   2) сколько стоит один штамп, если писать только его bbox (воксельный путь);
//   3) сколько стоит извлечение поверхности из воксельной сетки (surface nets)
//      против marching cubes на той же сетке;
//   4) сколько стоит инкрементальный штрих в поле без reset и без полной
//      полигонизации (т.е. поле, но с грязным регионом).
import * as THREE from 'three';
import { ISO, applyOps, createField, finalizeField, FIELD_EXTENT } from '../src/clay.js';

const MATERIAL = new THREE.MeshBasicMaterial();

function now() {
  return Number(process.hrtime.bigint()) / 1e6;
}

function time(fn, repeats = 1) {
  const t0 = now();
  for (let i = 0; i < repeats; i += 1) fn(i);
  return (now() - t0) / repeats;
}

function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.floor(sorted.length / 2)];
}

// ---------------------------------------------------------------- сцена
// Тело робота: несколько крупных шаров + трубы, как в реальном узле после
// 10–20 штрихов. Число операндов — главный множитель полной пересборки.
function makeOps(count) {
  const ops = [];
  for (let i = 0; i < count; i += 1) {
    const a = (i / count) * Math.PI * 2;
    ops.push({
      type: 'blob',
      mode: 'union',
      center: new THREE.Vector3(),
      radius: 0.16 + 0.04 * Math.sin(i),
      strengthFactor: 1.05,
      frame: new THREE.Matrix4().makeTranslation(Math.cos(a) * 0.3, Math.sin(a) * 0.3, 0),
    });
  }
  return ops;
}

// ---------------------------------------------------------------- 1. разбор
function breakdown(resolution, opCount) {
  const field = createField(resolution, MATERIAL);
  const ops = makeOps(opCount);
  const runs = 7;
  const reset = [];
  const apply = [];
  const fin = [];
  const update = [];

  for (let i = 0; i < runs; i += 1) {
    reset.push(time(() => field.reset()));
    apply.push(time(() => applyOps(field, ops)));
    fin.push(time(() => finalizeField(field)));
    update.push(time(() => field.update()));
  }

  const tris = Math.floor(field.geometry.drawRange.count / 3);
  const total = median(reset) + median(apply) + median(fin) + median(update);
  return {
    resolution,
    ops: opCount,
    cells: resolution ** 3,
    reset: median(reset),
    apply: median(apply),
    finalize: median(fin),
    update: median(update),
    total,
    tris,
    msPerOp: median(apply) / opCount,
  };
}

// ------------------------------------------------------- 2. воксельный штамп
// Настоящие воксели: сетка плотности, штамп пишет ТОЛЬКО свой bbox и только
// те ячейки, где меняется значение. Никакого прохода по всей сетке.
function voxelStamp(grid, size, cx, cy, cz, radius, additive) {
  const reach = radius * 1.18;
  const rGrid = (reach / 2) * size;
  const minX = Math.max(1, Math.floor(cx * size - rGrid));
  const maxX = Math.min(size - 2, Math.ceil(cx * size + rGrid));
  const minY = Math.max(1, Math.floor(cy * size - rGrid));
  const maxY = Math.min(size - 2, Math.ceil(cy * size + rGrid));
  const minZ = Math.max(1, Math.floor(cz * size - rGrid));
  const maxZ = Math.min(size - 2, Math.ceil(cz * size + rGrid));
  const inv = 1 / (reach * reach);
  const size2 = size * size;
  let touched = 0;

  for (let z = minZ; z <= maxZ; z += 1) {
    const dz = z / size - cz;
    const dz2 = dz * dz;
    for (let y = minY; y <= maxY; y += 1) {
      const dy = y / size - cy;
      const dyz2 = dz2 + dy * dy;
      const row = size2 * z + size * y;
      for (let x = minX; x <= maxX; x += 1) {
        const dx = x / size - cx;
        const d2 = (dyz2 + dx * dx) * inv;
        if (d2 >= 1) continue;
        const value = 1 - d2;
        const idx = row + x;
        if (additive) {
          if (value > grid[idx]) grid[idx] = value;
        } else {
          grid[idx] += value;
        }
        touched += 1;
      }
    }
  }
  return touched;
}

function voxelPath(resolution, strokeLen) {
  const size = resolution;
  const grid = new Float32Array(size ** 3);
  const cx = 0.5;
  const cy = 0.5;
  const cz = 0.5;
  let touched = 0;

  const stampMs = time(() => {
    touched = 0;
    for (let i = 0; i < strokeLen; i += 1) {
      touched += voxelStamp(grid, size, cx + (i / strokeLen) * 0.3, cy, cz, 0.2, true);
    }
  });

  return { resolution, strokeLen, stampMs, perStamp: stampMs / strokeLen, touched: touched / strokeLen, cells: size ** 3 };
}

// --------------------------------------------- 3. извлечение поверхности
// Surface nets на воксельной сетке — честный аналог marching cubes по цене.
function surfaceNets(grid, size) {
  const verts = [];
  const cellIndex = new Int32Array(size ** 3).fill(-1);
  const iso = 0.5;
  const s2 = size * size;

  for (let z = 1; z < size - 1; z += 1) {
    for (let y = 1; y < size - 1; y += 1) {
      for (let x = 1; x < size - 1; x += 1) {
        const i = s2 * z + size * y + x;
        const inside = grid[i] >= iso;
        // Клетка даёт вершину, если её знак отличается от соседа по любой оси.
        if (inside === (grid[i + 1] >= iso) && inside === (grid[i + size] >= iso) && inside === (grid[i + s2] >= iso)) continue;
        cellIndex[i] = verts.length / 3;
        verts.push((x / size) * 2 - 1, (y / size) * 2 - 1, (z / size) * 2 - 1);
      }
    }
  }
  // Квады по рёбрам, где знак меняется.
  let quads = 0;
  for (let z = 1; z < size - 1; z += 1) {
    for (let y = 1; y < size - 1; y += 1) {
      for (let x = 1; x < size - 1; x += 1) {
        const i = s2 * z + size * y + x;
        const a = grid[i] >= iso;
        if (a !== (grid[i + 1] >= iso)) quads += 1;
        if (a !== (grid[i + size] >= iso)) quads += 1;
        if (a !== (grid[i + s2] >= iso)) quads += 1;
      }
    }
  }
  return { verts: verts.length / 3, quads };
}

// ------------------------------------------------- 4. инкрементальное поле
// Поле без reset: накладываем один штамп в существующий буфер, затем
// полигонизуем. Отдельно мерим полигонизацию полной сетки и под-блока.
function incrementalField(resolution) {
  const field = createField(resolution, MATERIAL);
  const ops = makeOps(16);
  applyOps(field, ops);
  finalizeField(field);
  field.update();

  const stamp = {
    type: 'blob',
    mode: 'union',
    center: new THREE.Vector3(),
    radius: 0.2,
    strengthFactor: 1.05,
    frame: new THREE.Matrix4().makeTranslation(0.05, 0.05, 0.05),
  };
  const oneOp = time(() => applyOps(field, [stamp]));
  const fullUpdate = time(() => field.update());

  // Под-блок: сколько стоит полигонизация региона, а не всей сетки.
  const sub = Math.min(resolution, 32);
  const subField = createField(sub, MATERIAL);
  const subOps = makeOps(16);
  const subTotal = time(() => {
    subField.reset();
    applyOps(subField, subOps);
    finalizeField(subField);
    subField.update();
  });

  return { resolution, oneOp, fullUpdate, subResolution: sub, subTotal };
}

// ---------------------------------------------------------------- прогон
const lines = [];
const out = (s = '') => {
  lines.push(s);
  console.log(s);
};

out('=== 1. Из чего состоит пересборка узла (текущее амплитудное поле) ===');
out('res   cells    ops  reset   apply   seal   poly    total   tris   ms/op');
for (const res of [32, 40, 48, 64, 96]) {
  const r = breakdown(res, 16);
  out(
    `${String(r.resolution).padStart(3)}  ${String(r.cells).padStart(7)}  ${String(r.ops).padStart(3)}  ` +
    `${r.reset.toFixed(2).padStart(6)}  ${r.apply.toFixed(2).padStart(6)}  ${r.finalize.toFixed(2).padStart(5)}  ` +
    `${r.update.toFixed(2).padStart(5)}  ${r.total.toFixed(2).padStart(6)}  ${String(r.tris).padStart(6)}  ${r.msPerOp.toFixed(2)}`,
  );
}

out('');
out('=== 2. Зависимость apply от числа операндов (res 64) ===');
out('ops  apply   ms/op');
for (const count of [1, 4, 16, 32, 64]) {
  const r = breakdown(64, count);
  out(`${String(count).padStart(3)}  ${r.apply.toFixed(2).padStart(6)}  ${r.msPerOp.toFixed(3)}`);
}

out('');
out('=== 3. Воксельный путь: штамп пишет только свой bbox ===');
out('res   cells    штрих(20)  на штамп  ячеек/штамп  доля сетки');
for (const res of [32, 40, 48, 64, 96]) {
  const r = voxelPath(res, 20);
  out(
    `${String(r.resolution).padStart(3)}  ${String(r.cells).padStart(7)}  ${r.stampMs.toFixed(2).padStart(9)}  ` +
    `${r.perStamp.toFixed(3).padStart(8)}  ${String(r.touched).padStart(11)}  ${((r.touched / r.cells) * 100).toFixed(1)}%`,
  );
}

out('');
out('=== 4. Извлечение поверхности ===');
out('res   MC(poly)  surfaceNets  вершин   квадов');
for (const res of [32, 48, 64, 96]) {
  const field = createField(res, MATERIAL);
  applyOps(field, makeOps(16));
  finalizeField(field);
  const mc = time(() => field.update(), 5);

  const size = res;
  const grid = new Float32Array(size ** 3);
  for (let i = 0; i < 20; i += 1) voxelStamp(grid, size, 0.5 + (i / 20) * 0.3, 0.5, 0.5, 0.2, true);
  let nets = { verts: 0, quads: 0 };
  const netsMs = time(() => { nets = surfaceNets(grid, size); }, 3);
  out(
    `${String(res).padStart(3)}  ${mc.toFixed(2).padStart(8)}  ${netsMs.toFixed(2).padStart(11)}  ` +
    `${String(nets.verts).padStart(6)}  ${String(nets.quads).padStart(6)}`,
  );
}

out('');
out('=== 5. Поле без reset: один штамп + полигонизация ===');
out('res   один штамп  полная poly  под-блок 32³ (всё)');
for (const res of [48, 64, 96]) {
  const r = incrementalField(res);
  out(
    `${String(r.resolution).padStart(3)}  ${r.oneOp.toFixed(3).padStart(11)}  ${r.fullUpdate.toFixed(2).padStart(11)}  ` +
    `${r.subTotal.toFixed(2).padStart(15)}`,
  );
}

const fs = await import('node:fs/promises');
const outDir = new URL('../../research/field-vs-voxels/', import.meta.url); await fs.mkdir(outDir, { recursive: true });
await fs.writeFile(new URL('bench-result.txt', outDir), lines.join('\n') + '\n', 'utf8');
