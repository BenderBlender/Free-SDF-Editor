import * as THREE from 'three';

// Sparse brick storage, after Mike Turitzin's engine and the NVIDIA SBS paper.
//
// A brick is 8x8x8 samples = 7x7x7 cells. Neighbouring bricks share their
// boundary sample plane, which is what makes independently evaluated bricks
// watertight: the two bricks compute the same value at the shared face because
// they read the same operation, the same transform and the same kernel.
//
// Values are stored as 16-bit fixed point with a per-brick (min,max) range and
// colours as 8-bit RGB with a per-brick scale. That is 11 bytes per sample
// against 16 bytes for the dense Float32 field+palette, and — more importantly
// — only bricks that contain surface or near-surface material are allocated.
//
// The atlas is a flat pool of fixed-size slots with a page table (`meta`) and
// an LRU eviction order. This mirrors the texture atlas in the reference
// implementation: a lookup gives a slot, and a slot is a contiguous 512-sample
// block that could be uploaded to a 3D texture as-is.

export const BRICK_SIZE = 8;
export const BRICK_CELLS = BRICK_SIZE - 1;
export const BRICK_SAMPLES = BRICK_SIZE ** 3;

const Q_MAX = 32767;

export class BrickGrid {
  constructor(resolution, brickSize = BRICK_SIZE) {
    this.resolution = resolution;
    this.brickSize = brickSize;
    this.cells = brickSize - 1;
    this.bricksPerAxis = Math.max(1, Math.ceil((resolution - 1) / this.cells));
    // MarchingCubes samples its -1..1 box at 2/N, not 2/(N-1): the last
    // sample sits at 1-2/N and the outermost cell layer is never polygonised.
    // Matching that spacing is what keeps a brick boundary on the same sample
    // as the dense field; using 2/(N-1) accumulates half a cell of drift by
    // the middle of the grid.
    this.sampleStep = 2 / resolution;
  }

  key(bx, by, bz) {
    return `${bx},${by},${bz}`;
  }

  origin(index) {
    return index * this.cells;
  }

  brickCount() {
    return this.bricksPerAxis ** 3;
  }

  // Field-local (-1..1) AABB of a brick, clamped to the last partial brick.
  boxForBrick(bx, by, bz, target = new THREE.Box3()) {
    const h = this.sampleStep;
    const x0 = this.origin(bx);
    const y0 = this.origin(by);
    const z0 = this.origin(bz);
    const x1 = Math.min(this.resolution - 1, x0 + this.cells);
    const y1 = Math.min(this.resolution - 1, y0 + this.cells);
    const z1 = Math.min(this.resolution - 1, z0 + this.cells);
    target.min.set(-1 + x0 * h, -1 + y0 * h, -1 + z0 * h);
    target.max.set(-1 + x1 * h, -1 + y1 * h, -1 + z1 * h);
    return target;
  }

  rangeForBox(box, out = {}) {
    const h = this.sampleStep;
    const toIndex = (value) => {
      const sample = (value + 1) / h;
      return THREE.MathUtils.clamp(Math.floor(sample / this.cells), 0, this.bricksPerAxis - 1);
    };
    out.minX = toIndex(box.min.x);
    out.minY = toIndex(box.min.y);
    out.minZ = toIndex(box.min.z);
    out.maxX = toIndex(box.max.x);
    out.maxY = toIndex(box.max.y);
    out.maxZ = toIndex(box.max.z);
    return out;
  }
}

export class BrickAtlas {
  constructor({ capacity = 4096, brickSize = BRICK_SIZE } = {}) {
    this.brickSize = brickSize;
    this.samples = brickSize ** 3;
    this.capacity = capacity;
    // Allocate on first write. A document can hold twenty nodes, and most of
    // them are never edited; paying 10 MB of atlas per node up front was the
    // single largest memory cost in the package.
    this.values = null;
    this.colors = null;
    this.meta = new Map();
    this.free = [];
    for (let slot = capacity - 1; slot >= 0; slot -= 1) this.free.push(slot);
    this.stats = {
      hits: 0,
      misses: 0,
      writes: 0,
      evictions: 0,
      uniform: 0,
      slots: 0,
      peakSlots: 0,
    };
  }

  get size() {
    return this.meta.size;
  }

  has(key) {
    return this.meta.has(key);
  }

  touch(key) {
    const entry = this.meta.get(key);
    if (!entry) return null;
    this.meta.delete(key);
    this.meta.set(key, entry);
    this.stats.hits += 1;
    return entry;
  }

  ensureStorage() {
    if (this.values) return;
    this.values = new Int16Array(this.capacity * this.samples);
    this.colors = new Uint8Array(this.capacity * this.samples * 3);
  }

  acquire(key) {
    const existing = this.touch(key);
    if (existing) return existing;

    this.stats.misses += 1;
    let slot = this.free.pop();
    if (slot === undefined) {
      // Map preserves insertion order; the first entry is the least recently
      // used one. Evicting it is O(1) apart from the Map delete.
      const oldest = this.meta.keys().next().value;
      const victim = this.meta.get(oldest);
      slot = victim.slot;
      this.meta.delete(oldest);
      this.stats.evictions += 1;
    }
    this.ensureStorage();
    const entry = {
      slot,
      min: 0,
      max: 0,
      uniform: true,
      uniformValue: 0,
      colorScale: 0,
    };
    this.meta.set(key, entry);
    this.stats.slots = this.meta.size;
    this.stats.peakSlots = Math.max(this.stats.peakSlots, this.stats.slots);
    return entry;
  }

  // `values` and `palette` are Float32Array(BRICK_SAMPLES) and
  // Float32Array(BRICK_SAMPLES*3). A uniform brick costs no atlas space: it is
  // either empty space or solid interior, and both are represented by one
  // number.
  write(key, values, palette = null) {
    let min = Infinity;
    let max = -Infinity;
    for (let i = 0; i < this.samples; i += 1) {
      const value = values[i];
      if (value < min) min = value;
      if (value > max) max = value;
    }
    if (!Number.isFinite(min)) {
      min = 0;
      max = 0;
    }

    if (max - min < 1e-5) {
      const entry = this.acquire(key);
      entry.uniform = true;
      entry.uniformValue = min;
      entry.min = min;
      entry.max = min;
      entry.colorScale = 0;
      this.stats.writes += 1;
      this.stats.uniform += 1;
      return entry;
    }

    const entry = this.acquire(key);
    entry.uniform = false;
    entry.min = min;
    entry.max = max;
    const span = max - min;
    const base = entry.slot * this.samples;
    for (let i = 0; i < this.samples; i += 1) {
      const q = Math.round(((values[i] - min) / span) * (Q_MAX * 2) - Q_MAX);
      this.values[base + i] = THREE.MathUtils.clamp(q, -Q_MAX, Q_MAX);
    }

    if (palette) {
      let colorMax = 0;
      for (let i = 0; i < this.samples * 3; i += 1) {
        if (palette[i] > colorMax) colorMax = palette[i];
      }
      entry.colorScale = colorMax;
      const cbase = entry.slot * this.samples * 3;
      if (colorMax > 0) {
        const inv = 255 / colorMax;
        for (let i = 0; i < this.samples * 3; i += 1) {
          this.colors[cbase + i] = THREE.MathUtils.clamp(Math.round(palette[i] * inv), 0, 255);
        }
      }
    } else {
      entry.colorScale = 0;
    }
    this.stats.writes += 1;
    return entry;
  }

  read(key, outValues, outPalette = null) {
    const entry = this.touch(key);
    if (!entry) return false;
    if (entry.uniform) {
      outValues.fill(entry.uniformValue);
      if (outPalette) outPalette.fill(0);
      return true;
    }
    const base = entry.slot * this.samples;
    const span = entry.max - entry.min;
    for (let i = 0; i < this.samples; i += 1) {
      outValues[i] = entry.min + ((this.values[base + i] + Q_MAX) / (Q_MAX * 2)) * span;
    }
    if (outPalette) {
      const cbase = entry.slot * this.samples * 3;
      const scale = entry.colorScale / 255;
      for (let i = 0; i < this.samples * 3; i += 1) {
        outPalette[i] = this.colors[cbase + i] * scale;
      }
    }
    return true;
  }

  delete(key) {
    const entry = this.meta.get(key);
    if (!entry) return false;
    this.meta.delete(key);
    if (!entry.uniform) this.free.push(entry.slot);
    this.stats.slots = this.meta.size;
    return true;
  }

  clear() {
    this.meta.clear();
    this.free.length = 0;
    for (let slot = this.capacity - 1; slot >= 0; slot -= 1) this.free.push(slot);
    this.stats.slots = 0;
  }

  memoryBytes() {
    if (!this.values) return 0;
    return this.values.byteLength + this.colors.byteLength;
  }
}
