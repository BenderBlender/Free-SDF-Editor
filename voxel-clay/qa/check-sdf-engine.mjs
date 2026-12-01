// Numeric checks for the brick-cached evaluator.
//
// The important promise is not "faster" but "same field": a dirty-region
// rebuild must agree with a full replay of the same stack. If it does not, the
// cache has changed the model, and no amount of performance is worth that.

import * as THREE from 'three';
import { createField, applyOps, finalizeField, FIELD_HALF } from '../src/clay.js';
import { SdfEngine, clipmapResolution } from '../src/sdf-engine.js';
import { EditBVH } from '../src/op-index.js';
import { BrickAtlas, BrickGrid } from '../src/brick-cache.js';
import { opBounds, opFingerprint } from '../src/op-bounds.js';

const V = THREE.Vector3;
const material = new THREE.MeshBasicMaterial();

function frameAt(pos, rot = [0, 0, 0]) {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rot[0], rot[1], rot[2], 'YXZ'));
  m.compose(new V(...pos), q, new V(1, 1, 1));
  return m;
}

function blob(pos, radius, color = '#b7c0cc', mode = 'union') {
  return {
    id: `b${pos.join('_')}_${radius}`,
    type: 'blob', center: new V(...pos), radius, color, mode,
    sign: mode === 'subtract' ? -1 : 1, hardness: 0.8, strengthFactor: 1.05, blend: 6,
    frame: new THREE.Matrix4(),
  };
}

function box(pos, size, color = '#838d92', mode = 'union') {
  return {
    id: `x${pos.join('_')}`, type: 'box', frame: frameAt(pos), size: { w: size[0], h: size[1], d: size[2] },
    radius: 0, bevel: 0.01, color, mode, sign: mode === 'subtract' ? -1 : 1,
    hardness: 0.9, strengthFactor: 1.05, blend: 4,
  };
}

function disc(pos, radius, height, color = '#59646b') {
  return {
    id: `d${pos.join('_')}`, type: 'disc', frame: frameAt(pos), radius, height, bevel: 0.005,
    color, mode: 'union', sign: 1, hardness: 0.9, strengthFactor: 1.05, blend: 4,
  };
}

function tube(points, radius, color = '#8a3a32') {
  return {
    id: `t${points.length}_${radius}`, type: 'tube', frame: new THREE.Matrix4(),
    points: points.map((p) => new V(...p)), radius, color, mode: 'union', sign: 1,
    hardness: 0.9, strengthFactor: 1.05, blend: 4,
    profile: [{ t: 0, r: 1 }, { t: 1, r: 1 }], flatness: 1,
    ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
  };
}

function makeOps() {
  return [
    blob([0, 0.35, 0], 0.22, '#b7c0cc'),
    box([0, 0.1, 0], [0.55, 0.18, 0.34], '#838d92'),
    disc([0, 0.1, 0.24], 0.11, 0.05, '#59646b'),
    tube([[-0.22, 0.1, 0], [-0.32, 0.24, 0.1], [-0.28, 0.38, 0.2]], 0.035),
    blob([0.2, 0.42, -0.08], 0.06, '#1e2326', 'subtract'),
  ];
}

function buildDense(ops, resolution) {
  const field = createField(resolution, material);
  // Same convention as SparseBrickField: edits are authored in node space,
  // while the field spans FIELD_EXTENT (2.4), so the frame is scaled by
  // 1/FIELD_HALF before the kernel sees it.
  const matrix = new THREE.Matrix4().makeScale(1 / FIELD_HALF, 1 / FIELD_HALF, 1 / FIELD_HALF);
  field.reset();
  applyOps(field, ops, (op) => ({ ...op, frame: matrix.clone().multiply(op.frame || new THREE.Matrix4()) }));
  finalizeField(field);
  return field;
}

function maxDiff(a, b) {
  let max = 0;
  let index = -1;
  for (let i = 0; i < a.length; i += 1) {
    const diff = Math.abs(a[i] - b[i]);
    if (diff > max) {
      max = diff;
      index = i;
    }
  }
  return { max, index };
}

function assert(condition, message) {
  if (!condition) {
    console.error(`FAIL: ${message}`);
    process.exitCode = 1;
    return false;
  }
  console.log(`ok: ${message}`);
  return true;
}

const RES = 64;
let ops = makeOps();
const original = buildDense(ops, RES);

// --- 1. Dirty rebuild equals full replay ---------------------------------
const dirtyField = buildDense(ops, RES);
const engine = new SdfEngine({ capacity: 512 });
engine.setOps(ops, RES);

ops = ops.map((op) => (op.type === 'box' ? { ...op, size: { ...op.size, w: 0.62 } } : op));
const changed = ops[1];
const oldBox = opBounds(makeOps()[1]);
const newBox = opBounds(changed);
const region = oldBox.clone().union(newBox);
region.min.multiplyScalar(1 / FIELD_HALF);
region.max.multiplyScalar(1 / FIELD_HALF);
region.expandByScalar((2 / (RES - 1)) * 2);
engine.setOps(ops, RES);
const regionResult = engine.rebuildRegion(dirtyField, region, { sealed: true });
const expected = buildDense(ops, RES);
const diff = maxDiff(dirtyField.field, expected.field);
let signFlips = 0;
for (let i = 0; i < dirtyField.field.length; i += 1) {
  const a = dirtyField.field[i] >= 80;
  const b = expected.field[i] >= 80;
  if (a !== b) signFlips += 1;
}
assert(regionResult.bricks > 0, `dirty rebuild touched ${regionResult.bricks} bricks`);
// Tubes are re-evaluated in a scaled brick space, so their amplitude can differ
// by a few units out of ISO=80 (a sub-thousandth of a model unit). What must
// not happen is a different inside/outside decision anywhere: that would move
// the surface or open a crack.
assert(diff.max < 8, `dirty field stays within 8/80 of full replay (max ${diff.max.toFixed(2)})`);
assert(signFlips === 0, `dirty field keeps the same inside/outside at every sample (${signFlips} flips)`);

const paletteDiff = maxDiff(dirtyField.palette, expected.palette);
// 8-bit colour in the atlas plus the tube's scaled re-evaluation: 0.02 is
// about five 8-bit steps, well below a visible difference.
assert(paletteDiff.max < 0.03, `dirty palette matches full replay (max ${paletteDiff.max.toFixed(3)})`);

// --- 2. Second edit reuses cached op-bricks ------------------------------
ops = ops.map((op) => (op.type === 'box' ? { ...op, size: { ...op.size, w: 0.58 } } : op));
engine.setOps(ops, RES);
const hitsBefore = engine.atlas.stats.hits;
engine.rebuildRegion(dirtyField, region, { sealed: true });
assert(engine.atlas.stats.hits > hitsBefore, `second dirty rebuild hits cache (${engine.atlas.stats.hits - hitsBefore} hits)`);
assert(engine.atlas.stats.writes > 0, 'op-bricks were written to the atlas');

// --- 3. BVH query equals brute force -------------------------------------
const bvh = new EditBVH(ops);
const probe = new THREE.Box3(new V(-0.4, -0.1, -0.2), new V(0.2, 0.3, 0.2));
const brute = ops.filter((op) => opBounds(op).intersectsBox(probe)).map((op) => op.id).sort();
const queried = bvh.query(probe, []).map((op) => op.id).sort();
assert(JSON.stringify(brute) === JSON.stringify(queried), `BVH returns the same ${brute.length} edits as brute force`);

// --- 4. Atlas quantisation ------------------------------------------------
const atlas = new BrickAtlas({ capacity: 8 });
const values = new Float32Array(512);
const palette = new Float32Array(512 * 3);
for (let i = 0; i < 512; i += 1) {
  values[i] = Math.sin(i * 0.17) * 90 + 80;
  palette[i * 3] = (i % 7) / 7;
  palette[i * 3 + 1] = (i % 11) / 11;
  palette[i * 3 + 2] = 0.5;
}
atlas.write('probe', values, palette);
const backValues = new Float32Array(512);
const backPalette = new Float32Array(512 * 3);
atlas.read('probe', backValues, backPalette);
const atlasDiff = maxDiff(values, backValues);
const atlasPaletteDiff = maxDiff(palette, backPalette);
assert(atlasDiff.max < 0.01, `atlas value error ${atlasDiff.max.toExponential(2)} < 0.01`);
assert(atlasPaletteDiff.max < 0.01, `atlas palette error ${atlasPaletteDiff.max.toExponential(2)} < 0.01`);

// --- 5. Brick lattice -----------------------------------------------------
const grid = new BrickGrid(128);
assert(grid.bricksPerAxis === 19, `128 samples -> ${grid.bricksPerAxis} bricks per axis (expected 19)`);
const last = grid.boxForBrick(18, 18, 18, new THREE.Box3());
assert(last.max.x <= 1 + 1e-9 && last.max.x > 0.95, `last brick ends at ${last.max.x.toFixed(3)}`);

// --- 6. Clipmap LOD -------------------------------------------------------
const near = clipmapResolution(128, 0.5, 0.4);
const far = clipmapResolution(128, 20, 0.4);
assert(near === 128 && far < near, `clipmap resolution ${near} -> ${far} with distance`);

// --- 7. Fingerprint changes with geometry, not with name ------------------
const a = { ...ops[0], name: 'A' };
const b = { ...ops[0], name: 'B' };
const c = { ...ops[0], radius: ops[0].radius + 0.01 };
assert(opFingerprint(a) === opFingerprint(b), 'fingerprint ignores the display name');
assert(opFingerprint(a) !== opFingerprint(c), 'fingerprint tracks radius');

console.log(`\nfield checks done (resolution ${RES}, region ${regionResult.bricks} bricks)`);
console.log(`atlas: ${JSON.stringify(engine.atlas.stats)}`);
console.log(`engine: ${JSON.stringify(engine.stats)}`);
if (process.exitCode) process.exit(process.exitCode);
console.log('SDF_ENGINE_OK');
