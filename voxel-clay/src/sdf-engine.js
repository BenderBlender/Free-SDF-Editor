import * as THREE from 'three';
import {
  FIELD_HALF, ISO, applyOperation, mergeValue, opMode,
} from './clay.js';
import { BrickAtlas, BrickGrid, BRICK_SIZE, BRICK_SAMPLES } from './brick-cache.js';
import { EditBVH } from './op-index.js';
import { isSeparable, opFingerprint } from './op-bounds.js';

// A cached, brick-tiled evaluator for the amplitude field.
//
// The reference engine (Mike Turitzin) stores a scene as an ordered list of SDF
// edits and caches the distance function sparsely in 8^3 bricks. This module
// does the same for our amplitude field:
//
//   * every edit gets an AABB; a BVH answers "which edits can touch this brick";
//   * an edit's contribution to a brick is evaluated once and cached in an
//     atlas, keyed by (edit fingerprint, brick);
//   * a changed edit dirties only the bricks in the union of its old and new
//     bounds; those bricks are re-merged from the cached contributions and
//     written back into the dense field that marching cubes consumes.
//
// The dense field stays the rendering source of truth. That is deliberate: our
// kernels are amplitude kernels, not true distance functions, and marching
// cubes needs a watertight shared grid. The cache removes the replay cost
// without changing the surface by one vertex.

const TEMP_SIZE = BRICK_SIZE + 2;
const TEMP_SAMPLES = TEMP_SIZE ** 3;

// Same window as sealField() in clay.js. A dirty rebuild must reproduce the
// already-sealed border exactly; calling sealField() again would multiply the
// window twice and eat the shell.
const SEAL_INNER = 0.88;
const SEAL_OUTER = 0.975;

function sealWindow(i, n) {
  const t = Math.abs((2 * i) / n - 1);
  const s = THREE.MathUtils.clamp((t - SEAL_INNER) / (SEAL_OUTER - SEAL_INNER), 0, 1);
  return 1 - s * s * (3 - 2 * s);
}

function hashString(text) {
  let hash = 0x811c9dc5;
  for (let i = 0; i < text.length; i += 1) {
    hash ^= text.charCodeAt(i);
    hash = Math.imul(hash, 0x01000193);
  }
  return (hash >>> 0).toString(36);
}

export class SdfEngine {
  constructor({ capacity = 4096 } = {}) {
    this.atlas = new BrickAtlas({ capacity });
    this.bvh = new EditBVH([]);
    this.ops = [];
    this.opKeys = new Map();
    this.grid = null;
    // One reusable 10^3 scratch field. Evaluating a brick used to allocate
    // 4 KB of Float32 arrays per edit per brick, which is thousands of short
    // lived allocations during a parameter drag.
    this.temp = {
      size: TEMP_SIZE,
      field: new Float32Array(TEMP_SAMPLES),
      palette: new Float32Array(TEMP_SAMPLES * 3),
      userData: { maxRadius: 1e4, brick: true },
    };
    this.separable = true;
    this.nonSeparable = [];
    this.stats = {
      setOps: 0,
      regionRebuilds: 0,
      bricks: 0,
      opBricks: 0,
      evaluated: 0,
      cacheHits: 0,
      skipped: 0,
      mergedSamples: 0,
      ms: 0,
    };
  }

  setOps(ops, resolution) {
    this.ops = ops.slice();
    this.grid = new BrickGrid(resolution);
    this.bvh.build(this.ops);
    this.nonSeparable = this.ops.filter((op) => !isSeparable(op));
    this.separable = this.nonSeparable.length === 0;
    // Fingerprints are computed once per rebuild. The UI mutates operations in
    // place, so caching them on the object would happily reuse a stale key
    // after a radius or position change.
    this.opKeys.clear();
    for (const op of this.ops) {
      this.opKeys.set(op, `${op.id || 'op'}:${hashString(opFingerprint(op))}`);
    }
    this.stats.setOps += 1;
    return this;
  }

  opKey(op) {
    return this.opKeys.get(op) || `${op.id || 'op'}:unknown`;
  }

  // The brick's AABB in node space. The BVH stores edit bounds in node space,
  // while the brick grid lives in the field's -1..1 box.
  nodeBoxForBrick(grid, bx, by, bz, target = new THREE.Box3()) {
    grid.boxForBrick(bx, by, bz, target);
    target.min.multiplyScalar(FIELD_HALF);
    target.max.multiplyScalar(FIELD_HALF);
    return target;
  }

  // Evaluate one edit into one brick. The temporary field is 10^3 samples:
  // one apron sample on each side so the kernel's own 1..size-2 clamp still
  // writes the brick's eight boundary samples. This is the piece that makes
  // independent bricks agree at their shared face.
  evaluateOpBrick(op, grid, bx, by, bz, outValues, outPalette) {
    const box = grid.boxForBrick(bx, by, bz, new THREE.Box3());
    const center = box.getCenter(new THREE.Vector3());
    const h = grid.sampleStep;
    // Temp sample t=1..8 must land on brick samples 0..7. Marching cubes spaces
    // its samples by 2/TEMP_SIZE, so the matrix scale is (N-1)/TEMP_SIZE and
    // the window centre shifts half a cell.
    const k = grid.resolution / TEMP_SIZE;
    center.addScaledVector(new THREE.Vector3(1, 1, 1), h * 0.5);
    // Two coordinate systems meet here: edit frames are in node space, the
    // brick grid and `center` are in field-local space (node / FIELD_HALF).
    // Mapping node -> temp therefore carries k / FIELD_HALF, not k. Getting
    // this wrong shifts every cached brick by one sample and makes a dirty
    // rebuild disagree with a full replay at the brick seams.
    const scale = k / FIELD_HALF;
    const matrix = new THREE.Matrix4().makeScale(scale, scale, scale);
    matrix.setPosition(-center.x * k, -center.y * k, -center.z * k);

    const temp = this.temp;
    temp.field.fill(0);
    temp.palette.fill(0);
    const frame = matrix.clone().multiply(op.frame || new THREE.Matrix4());
    applyOperation(temp, {
      ...op,
      frame,
      // Ask for the raw positive kernel value. The edit's real boolean mode is
      // applied by the merge pass, where the accumulated field is available.
      mode: 'union',
      sign: 1,
      blend: 0,
    });

    for (let z = 0; z < BRICK_SIZE; z += 1) {
      for (let y = 0; y < BRICK_SIZE; y += 1) {
        for (let x = 0; x < BRICK_SIZE; x += 1) {
          const src = (x + 1) + TEMP_SIZE * (y + 1) + TEMP_SIZE * TEMP_SIZE * (z + 1);
          const dst = x + BRICK_SIZE * y + BRICK_SIZE * BRICK_SIZE * z;
          outValues[dst] = temp.field[src];
          outPalette[dst * 3] = temp.palette[src * 3];
          outPalette[dst * 3 + 1] = temp.palette[src * 3 + 1];
          outPalette[dst * 3 + 2] = temp.palette[src * 3 + 2];
        }
      }
    }
  }

  opBrick(op, grid, bx, by, bz, values, palette) {
    const key = `${this.opKey(op)}@${grid.resolution}#${bx},${by},${bz}`;
    if (this.atlas.read(key, values, palette)) {
      this.stats.cacheHits += 1;
      return;
    }
    this.evaluateOpBrick(op, grid, bx, by, bz, values, palette);
    this.atlas.write(key, values, palette);
    this.stats.evaluated += 1;
  }

  // Merge all edits that touch one brick, in stack order, then write the brick
  // into the dense field. Returns the number of edits that were considered.
  mergeBrick(field, grid, bx, by, bz, values, palette, scratchValues, scratchPalette, sealed) {
    const nodeBox = this.nodeBoxForBrick(grid, bx, by, bz, new THREE.Box3());
    const indices = this.bvh.queryIndices(nodeBox, []);
    indices.sort((a, b) => a - b);
    values.fill(0);
    palette.fill(0);

    let hasContent = false;
    for (const index of indices) {
      const op = this.ops[index];
      if (!op || op.enabled === false) continue;
      if (!isSeparable(op)) {
        // Should not happen: the caller falls back to a dense replay when a
        // field-dependent edit is present.
        this.stats.skipped += 1;
        continue;
      }
      this.opBrick(op, grid, bx, by, bz, scratchValues, scratchPalette);
      let mode = opMode(op);
      if (mode === 'intersect' && !hasContent) mode = 'union';
      const blend = op.blend || 0;
      for (let i = 0; i < BRICK_SAMPLES; i += 1) {
        values[i] = mergeValue(values[i], scratchValues[i], mode, blend);
      }
      if (mode !== 'subtract') {
        for (let i = 0; i < BRICK_SAMPLES * 3; i += 1) palette[i] += scratchPalette[i];
        hasContent = true;
      }
      this.stats.opBricks += 1;
    }

    const n = field.size;
    const data = field.field;
    const fieldPalette = field.palette;
    const x0 = grid.origin(bx);
    const y0 = grid.origin(by);
    const z0 = grid.origin(bz);
    let written = 0;

    for (let z = 0; z < BRICK_SIZE; z += 1) {
      const gz = z0 + z;
      if (gz >= n) break;
      const wz = sealed ? sealWindow(gz, n) : 1;
      for (let y = 0; y < BRICK_SIZE; y += 1) {
        const gy = y0 + y;
        if (gy >= n) break;
        const wy = sealed ? Math.min(wz, sealWindow(gy, n)) : 1;
        for (let x = 0; x < BRICK_SIZE; x += 1) {
          const gx = x0 + x;
          if (gx >= n) break;
          const src = x + BRICK_SIZE * y + BRICK_SIZE * BRICK_SIZE * z;
          const dst = gx + n * gy + n * n * gz;
          // sealField() caps amplitudes at ISO*1.25 before applying the border
          // window. The cap does not move the surface, but a dirty patch must
          // reproduce it or it would disagree with every untouched brick.
          data[dst] = Math.min(values[src], ISO * 1.25) * (sealed ? Math.min(wy, sealWindow(gx, n)) : 1);
          const p3 = dst * 3;
          const s3 = src * 3;
          const r = palette[s3];
          const g = palette[s3 + 1];
          const b = palette[s3 + 2];
          const max = Math.max(r, g, b);
          const inv = max > 1 ? 1 / max : 1;
          fieldPalette[p3] = r * inv;
          fieldPalette[p3 + 1] = g * inv;
          fieldPalette[p3 + 2] = b * inv;
          written += 1;
        }
      }
    }
    this.stats.mergedSamples += written;
    return indices.length;
  }

  // Rebuild only the bricks touched by `box` (field-local). The dense field is
  // patched in place, so everything outside the box keeps its previous values
  // and the mesh stays watertight.
  rebuildRegion(field, box, { sealed = true } = {}) {
    if (!this.grid || this.grid.resolution !== field.size) {
      this.setOps(this.ops, field.size);
    }
    const grid = this.grid;
    const started = performance.now();
    const range = grid.rangeForBox(box, {});
    const values = new Float32Array(BRICK_SAMPLES);
    const palette = new Float32Array(BRICK_SAMPLES * 3);
    const scratchValues = new Float32Array(BRICK_SAMPLES);
    const scratchPalette = new Float32Array(BRICK_SAMPLES * 3);
    let bricks = 0;

    for (let bz = range.minZ; bz <= range.maxZ; bz += 1) {
      for (let by = range.minY; by <= range.maxY; by += 1) {
        for (let bx = range.minX; bx <= range.maxX; bx += 1) {
          this.mergeBrick(field, grid, bx, by, bz, values, palette, scratchValues, scratchPalette, sealed);
          bricks += 1;
        }
      }
    }

    this.stats.regionRebuilds += 1;
    this.stats.bricks += bricks;
    this.stats.ms += performance.now() - started;
    return { bricks, range };
  }

  // A dense replay is still the correctness anchor. The cache is populated
  // lazily on the next dirty rebuild; that keeps the first build as fast as it
  // is today and avoids paying for bricks the user never touches.
  noteFullBuild() {
    this.stats.cacheHits = 0;
  }

  brickStats() {
    return {
      ...this.stats,
      atlas: { ...this.atlas.stats, bytes: this.atlas.memoryBytes() },
      bvh: { nodes: this.bvh.nodeCount, ops: this.ops.length },
      separable: this.separable,
      grid: this.grid ? {
        resolution: this.grid.resolution,
        bricksPerAxis: this.grid.bricksPerAxis,
        brickCount: this.grid.brickCount(),
      } : null,
    };
  }
}

// View-dependent resolution, after the geometry clipmap idea: each doubling of
// distance halves the resolution. In the modelling package this replaces the
// flat "coarse while sculpting" cap with a distance-aware one. The levels are
// powers of two so a cached brick at level L can be reused at level L+1 by
// taking every second sample.
export function clipmapResolution(baseResolution, distance, radius, min = 32) {
  const span = Math.max(radius, 0.05);
  const ratio = Math.max(0, distance / (span * 3));
  const level = Math.min(4, Math.floor(Math.log2(Math.max(1, ratio))));
  return Math.max(min, Math.round(baseResolution / 2 ** level));
}
