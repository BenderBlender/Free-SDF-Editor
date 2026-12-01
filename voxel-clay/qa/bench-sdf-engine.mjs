// Benchmark: dirty-region rebuild against a full replay, at modelling
// resolutions. The number that matters is evaluation time; polygonisation is
// still MarchingCubes over the dense field and is reported separately so the
// two costs are not confused.

import * as THREE from 'three';
import { createField, applyOps, finalizeField, FIELD_HALF } from '../src/clay.js';
import { SdfEngine } from '../src/sdf-engine.js';
import { opBounds } from '../src/op-bounds.js';

const V = THREE.Vector3;
const material = new THREE.MeshBasicMaterial();
const N = 128;

function frameAt(pos, rot = [0, 0, 0]) {
  const m = new THREE.Matrix4();
  m.compose(new V(...pos), new THREE.Quaternion().setFromEuler(new THREE.Euler(...rot, 'YXZ')), new V(1, 1, 1));
  return m;
}

function makeOps(count = 60) {
  const ops = [];
  for (let i = 0; i < count; i += 1) {
    const a = (i / count) * Math.PI * 2;
    const ring = 0.35 + (i % 5) * 0.04;
    const pos = [Math.cos(a) * ring, 0.1 + (i % 7) * 0.045, Math.sin(a) * ring];
    if (i % 3 === 0) {
      ops.push({
        id: `box${i}`, type: 'box', frame: frameAt(pos), size: { w: 0.16, h: 0.09, d: 0.12 },
        radius: 0, bevel: 0.008, color: '#838d92', mode: 'union', sign: 1,
        hardness: 0.9, strengthFactor: 1.05, blend: 4,
      });
    } else {
      ops.push({
        id: `blob${i}`, type: 'blob', center: new V(...pos), radius: 0.07 + (i % 4) * 0.01,
        frame: new THREE.Matrix4(), color: '#b7c0cc', mode: 'union', sign: 1,
        hardness: 0.8, strengthFactor: 1.05, blend: 6,
      });
    }
  }
  return ops;
}

function buildFull(ops) {
  const field = createField(N, material);
  const matrix = new THREE.Matrix4().makeScale(1 / FIELD_HALF, 1 / FIELD_HALF, 1 / FIELD_HALF);
  const started = performance.now();
  field.reset();
  applyOps(field, ops, (op) => ({ ...op, frame: matrix.clone().multiply(op.frame || new THREE.Matrix4()) }));
  finalizeField(field);
  const evaluation = performance.now() - started;
  const polyStart = performance.now();
  field.update();
  return { field, evaluation, polygonisation: performance.now() - polyStart };
}

function time(label, fn, runs = 5) {
  fn();
  const samples = [];
  for (let i = 0; i < runs; i += 1) {
    const started = performance.now();
    fn();
    samples.push(performance.now() - started);
  }
  samples.sort((a, b) => a - b);
  const median = samples[samples.length >> 1];
  console.log(`${label.padEnd(34)} ${median.toFixed(2)} ms`);
  return median;
}

let ops = makeOps(60);
const base = buildFull(ops);
console.log(`\n=== SDF engine @ ${N}^3, ${ops.length} edits ===`);
console.log(`full evaluation                      ${base.evaluation.toFixed(2)} ms`);
console.log(`marching cubes                       ${base.polygonisation.toFixed(2)} ms`);

const engine = new SdfEngine({ capacity: 4096 });
engine.setOps(ops, N);

// Warm the cache for the region the first edit touches, then measure the
// second edit of the same kind. This is the real interaction: drag a value,
// see the model update.
const target = ops[0];
let current = { ...target, size: { ...target.size, w: 0.17 } };
const oldBox = opBounds(target);
const newBox = opBounds(current);
const region = oldBox.clone().union(newBox);
region.min.multiplyScalar(1 / FIELD_HALF);
region.max.multiplyScalar(1 / FIELD_HALF);
region.expandByScalar((2 / (N - 1)) * 2);

engine.setOps(ops, N);
engine.rebuildRegion(base.field, region, { sealed: true });

const dirty = time('dirty region (cached)', () => {
  ops = ops.map((op, i) => (i === 0 ? current : op));
  engine.setOps(ops, N);
  engine.rebuildRegion(base.field, region, { sealed: true });
});

const fullEval = time('full replay (same stack)', () => {
  const matrix = new THREE.Matrix4().makeScale(1 / FIELD_HALF, 1 / FIELD_HALF, 1 / FIELD_HALF);
  const field = base.field;
  field.reset();
  applyOps(field, ops, (op) => ({ ...op, frame: matrix.clone().multiply(op.frame || new THREE.Matrix4()) }));
  finalizeField(field);
}, 3);

console.log(`\nspeedup (evaluation only)            ${(fullEval / dirty).toFixed(1)}x`);
console.log(`bricks in region                     ${engine.stats.bricks}`);
console.log(`atlas                                ${JSON.stringify(engine.atlas.stats)}`);
console.log(`engine                               ${JSON.stringify(engine.stats)}`);
