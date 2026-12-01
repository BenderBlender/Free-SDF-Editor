// The brick mesher must produce the same closed surface as the whole-field
// marching cubes, and a dirty brick rebuild must produce the same triangles as
// a full one. Both are checked by counting open edges on the non-indexed mesh:
// a shared face that is polygonised twice with different numbers shows up as an
// open edge immediately.

import * as THREE from 'three';
import { createField, applyOps, finalizeField, FIELD_HALF, ISO } from '../src/clay.js';
import { BrickGrid } from '../src/brick-cache.js';
import { BrickMesher } from '../src/brick-mesher.js';

const V = THREE.Vector3;
const material = new THREE.MeshBasicMaterial();

function frameAt(pos) {
  const m = new THREE.Matrix4();
  m.compose(new V(...pos), new THREE.Quaternion(), new V(1, 1, 1));
  return m;
}

function ops() {
  return [
    {
      id: 'body', type: 'blob', center: new V(0, 0.1, 0), radius: 0.28,
      frame: new THREE.Matrix4(), color: '#b7c0cc', mode: 'union', sign: 1,
      hardness: 0.8, strengthFactor: 1.05, blend: 6,
    },
    {
      id: 'plate', type: 'box', frame: frameAt([0.18, 0.2, 0.06]),
      size: { w: 0.24, h: 0.1, d: 0.18 }, radius: 0.02, bevel: 0.012,
      color: '#838d92', mode: 'union', sign: 1, hardness: 0.9, strengthFactor: 1.05, blend: 4,
    },
    {
      id: 'cut', type: 'blob', center: new V(-0.1, 0.24, -0.1), radius: 0.09,
      frame: new THREE.Matrix4(), color: '#1e2326', mode: 'subtract', sign: -1,
      hardness: 0.95, strengthFactor: 1.05, blend: 0,
    },
  ];
}

function buildField(resolution) {
  const field = createField(resolution, material);
  const matrix = new THREE.Matrix4().makeScale(1 / FIELD_HALF, 1 / FIELD_HALF, 1 / FIELD_HALF);
  field.reset();
  applyOps(field, ops(), (op) => ({ ...op, frame: matrix.clone().multiply(op.frame || new THREE.Matrix4()) }));
  finalizeField(field);
  return field;
}

function openEdges(positions) {
  const counts = new Map();
  const key = (x, y, z) => `${Math.round(x * 1e5)},${Math.round(y * 1e5)},${Math.round(z * 1e5)}`;
  const triangles = positions.length / 9;
  for (let t = 0; t < triangles; t += 1) {
    const base = t * 9;
    const a = key(positions[base], positions[base + 1], positions[base + 2]);
    const b = key(positions[base + 3], positions[base + 4], positions[base + 5]);
    const c = key(positions[base + 6], positions[base + 7], positions[base + 8]);
    for (const [u, v] of [[a, b], [b, c], [c, a]]) {
      const edge = u < v ? `${u}|${v}` : `${v}|${u}`;
      counts.set(edge, (counts.get(edge) || 0) + 1);
    }
  }
  let open = 0;
  for (const count of counts.values()) if (count !== 2) open += 1;
  return open;
}

function bounds(positions) {
  const box = new THREE.Box3();
  for (let i = 0; i < positions.length; i += 3) {
    box.expandByPoint(new V(positions[i], positions[i + 1], positions[i + 2]));
  }
  return box;
}

function assert(condition, message) {
  if (!condition) {
    console.error(`FAIL: ${message}`);
    process.exitCode = 1;
  } else {
    console.log(`ok: ${message}`);
  }
}

const N = 64;
const field = buildField(N);
const grid = new BrickGrid(N);
const mesher = new BrickMesher(field, grid);

// --- 1. Whole-field reference --------------------------------------------
field.update();
const reference = field.geometry.getAttribute('position');
const refCount = Math.min(reference.count, field.geometry.drawRange.count);
const refPositions = new Float32Array(refCount * 3);
for (let i = 0; i < refCount; i += 1) {
  refPositions[i * 3] = reference.getX(i);
  refPositions[i * 3 + 1] = reference.getY(i);
  refPositions[i * 3 + 2] = reference.getZ(i);
}
const refBox = bounds(refPositions);
const refTris = refCount / 3;

// --- 2. Brick mesh --------------------------------------------------------
const tris = mesher.rebuildAll();
const brick = mesher.geometry.getAttribute('position');
const brickPositions = new Float32Array(brick.count * 3);
for (let i = 0; i < brick.count; i += 1) {
  brickPositions[i * 3] = brick.getX(i);
  brickPositions[i * 3 + 1] = brick.getY(i);
  brickPositions[i * 3 + 2] = brick.getZ(i);
}
const brickBox = bounds(brickPositions);
const open = openEdges(brickPositions);

console.log(`reference triangles ${refTris}, brick triangles ${tris}`);
console.log(`reference bbox ${refBox.min.toArray().map((v) => v.toFixed(3))} .. ${refBox.max.toArray().map((v) => v.toFixed(3))}`);
console.log(`brick bbox     ${brickBox.min.toArray().map((v) => v.toFixed(3))} .. ${brickBox.max.toArray().map((v) => v.toFixed(3))}`);

assert(tris > 1000, `brick mesh has ${tris} triangles`);
assert(Math.abs(tris - refTris) / refTris < 0.02, `triangle count within 2% of whole-field MC (${refTris} vs ${tris})`);
assert(open === 0, `brick mesh is closed (${open} open edges)`);
assert(refBox.min.distanceTo(brickBox.min) < 0.002 && refBox.max.distanceTo(brickBox.max) < 0.002, 'brick mesh bounds match the field surface');

// --- 3. Dirty brick rebuild ----------------------------------------------
// Change one blob inside one brick; rebuild only the bricks in its box and
// compare with a full brick rebuild.
const changed = ops();
changed[0].radius = 0.30;
const matrix = new THREE.Matrix4().makeScale(1 / FIELD_HALF, 1 / FIELD_HALF, 1 / FIELD_HALF);
field.reset();
applyOps(field, changed, (op) => ({ ...op, frame: matrix.clone().multiply(op.frame || new THREE.Matrix4()) }));
finalizeField(field);

const fullMesher = new BrickMesher(field, grid);
const fullTris = fullMesher.rebuildAll();

const box = new THREE.Box3(new V(-0.32, -0.24, -0.32), new V(0.32, 0.44, 0.32));
const list = [];
const range = grid.rangeForBox(box, {});
for (let bz = range.minZ; bz <= range.maxZ; bz += 1) {
  for (let by = range.minY; by <= range.maxY; by += 1) {
    for (let bx = range.minX; bx <= range.maxX; bx += 1) list.push({ bx, by, bz });
  }
}
const dirtyTris = mesher.rebuildBricks(list);
assert(Math.abs(dirtyTris - fullTris) / fullTris < 0.02, `dirty brick mesh matches full brick mesh (${dirtyTris} vs ${fullTris})`);

// --- 4. Degenerate triangles ---------------------------------------------
let degenerate = 0;
for (let t = 0; t < brickPositions.length / 9; t += 1) {
  const b = t * 9;
  const ax = brickPositions[b + 3] - brickPositions[b];
  const ay = brickPositions[b + 4] - brickPositions[b + 1];
  const az = brickPositions[b + 5] - brickPositions[b + 2];
  const bx = brickPositions[b + 6] - brickPositions[b];
  const by = brickPositions[b + 7] - brickPositions[b + 1];
  const bz = brickPositions[b + 8] - brickPositions[b + 2];
  const cx = ay * bz - az * by;
  const cy = az * bx - ax * bz;
  const cz = ax * by - ay * bx;
  if (Math.hypot(cx, cy, cz) < 1e-10) degenerate += 1;
}
assert(degenerate === 0, `no degenerate triangles (${degenerate})`);

console.log(`\nmesher: ${JSON.stringify(mesher.stats)}`);
if (process.exitCode) process.exit(process.exitCode);
console.log('BRICK_MESHER_OK');
