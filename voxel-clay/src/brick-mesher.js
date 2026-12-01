import * as THREE from 'three';
import { ISO } from './clay.js';
import { BRICK_SIZE, BRICK_CELLS } from './brick-cache.js';
import { EDGE_TABLE, TRI_TABLE } from './marching-tables.js';

// Marching cubes per brick.
//
// Three's MarchingCubes polygonises a whole -1..1 field and never touches its
// outermost cell layer, which is exactly why sub-bricks used to leave seams.
// Here a brick owns 7^3 cells but reads its eight boundary samples from the
// shared dense grid, so two neighbouring bricks compute the same vertex on the
// shared face from the same numbers. The output is one BufferGeometry per node,
// merged from per-brick arrays: a dirty rebuild only polygonises the bricks in
// the dirty box and then concatenates the cached arrays.

// Corner order and cube-index bits match Three's MarchingCubes, so the same
// EDGE_TABLE/TRI_TABLE produce the same surface.
const CORNERS = [
  [0, 0, 0], [1, 0, 0], [0, 1, 0], [1, 1, 0],
  [0, 0, 1], [1, 0, 1], [0, 1, 1], [1, 1, 1],
];
const CORNER_BITS = [1, 2, 8, 4, 16, 32, 128, 64];
const EDGES = [
  [0, 1], [1, 3], [2, 3], [0, 2],
  [4, 5], [5, 7], [6, 7], [4, 6],
  [0, 4], [1, 5], [3, 7], [2, 6],
];

const DEFAULT_COLOR = [0.72, 0.75, 0.8];

export class BrickMesher {
  constructor(field, grid) {
    this.field = field;
    this.grid = grid;
    this.bricks = new Map();
    this.geometry = null;
    this.stats = { polygonised: 0, cells: 0, triangles: 0, merges: 0, ms: 0 };
  }

  key(bx, by, bz) {
    return `${bx},${by},${bz}`;
  }

  sample(gx, gy, gz) {
    const n = this.field.size;
    const x = gx < 0 ? 0 : gx >= n ? n - 1 : gx;
    const y = gy < 0 ? 0 : gy >= n ? n - 1 : gy;
    const z = gz < 0 ? 0 : gz >= n ? n - 1 : gz;
    return this.field.field[x + n * y + n * n * z];
  }

  // Central difference, same orientation as Three: positive inside means the
  // gradient points inward, so the outward normal is field[x-1]-field[x+1].
  normalAt(gx, gy, gz, out) {
    out.set(
      this.sample(gx - 1, gy, gz) - this.sample(gx + 1, gy, gz),
      this.sample(gx, gy - 1, gz) - this.sample(gx, gy + 1, gz),
      this.sample(gx, gy, gz - 1) - this.sample(gx, gy, gz + 1),
    );
    if (out.lengthSq() < 1e-12) out.set(0, 1, 0);
    else out.normalize();
    return out;
  }

  polygonizeBrick(bx, by, bz) {
    const n = this.field.size;
    const grid = this.grid;
    const x0 = grid.origin(bx);
    const y0 = grid.origin(by);
    const z0 = grid.origin(bz);
    const cellsX = Math.min(BRICK_CELLS, n - 1 - x0);
    const cellsY = Math.min(BRICK_CELLS, n - 1 - y0);
    const cellsZ = Math.min(BRICK_CELLS, n - 1 - z0);
    if (cellsX <= 0 || cellsY <= 0 || cellsZ <= 0) return null;

    const values = new Float32Array(BRICK_SIZE ** 3);
    const normals = new Float32Array(BRICK_SIZE ** 3 * 3);
    const colors = new Float32Array(BRICK_SIZE ** 3 * 3);
    let min = Infinity;
    let max = -Infinity;
    const normal = new THREE.Vector3();

    for (let z = 0; z < BRICK_SIZE; z += 1) {
      for (let y = 0; y < BRICK_SIZE; y += 1) {
        for (let x = 0; x < BRICK_SIZE; x += 1) {
          const i = x + BRICK_SIZE * y + BRICK_SIZE * BRICK_SIZE * z;
          const gx = x0 + x;
          const gy = y0 + y;
          const gz = z0 + z;
          const value = gx < n && gy < n && gz < n
            ? this.field.field[gx + n * gy + n * n * gz]
            : 0;
          values[i] = value;
          if (value < min) min = value;
          if (value > max) max = value;
          this.normalAt(gx, gy, gz, normal);
          normals[i * 3] = normal.x;
          normals[i * 3 + 1] = normal.y;
          normals[i * 3 + 2] = normal.z;
          const p3 = (gx + n * gy + n * n * gz) * 3;
          if (gx < n && gy < n && gz < n) {
            const r = this.field.palette[p3];
            const g = this.field.palette[p3 + 1];
            const b = this.field.palette[p3 + 2];
            // An unpainted cell is black in the palette array. Use the clay
            // default only when all three channels are exactly zero, so a
            // deliberately black material stays black.
            if (r === 0 && g === 0 && b === 0) {
              colors[i * 3] = DEFAULT_COLOR[0];
              colors[i * 3 + 1] = DEFAULT_COLOR[1];
              colors[i * 3 + 2] = DEFAULT_COLOR[2];
            } else {
              colors[i * 3] = r;
              colors[i * 3 + 1] = g;
              colors[i * 3 + 2] = b;
            }
          }
        }
      }
    }
    this.stats.cells += cellsX * cellsY * cellsZ;

    // No cell can cross the isosurface if every corner is on one side.
    if (min >= ISO || max < ISO) return null;

    const positions = [];
    const outNormals = [];
    const outColors = [];
    const h = grid.sampleStep;
    const vx = new Float32Array(12);
    const vy = new Float32Array(12);
    const vz = new Float32Array(12);
    const vnx = new Float32Array(12);
    const vny = new Float32Array(12);
    const vnz = new Float32Array(12);
    const vr = new Float32Array(12);
    const vg = new Float32Array(12);
    const vb = new Float32Array(12);

    for (let cz = 0; cz < cellsZ; cz += 1) {
      for (let cy = 0; cy < cellsY; cy += 1) {
        for (let cx = 0; cx < cellsX; cx += 1) {
          let cubeindex = 0;
          const cornerValue = new Float32Array(8);
          for (let c = 0; c < 8; c += 1) {
            const [ox, oy, oz] = CORNERS[c];
            const i = (cx + ox) + BRICK_SIZE * (cy + oy) + BRICK_SIZE * BRICK_SIZE * (cz + oz);
            const value = values[i];
            cornerValue[c] = value;
            if (value < ISO) cubeindex |= CORNER_BITS[c];
          }
          const bits = EDGE_TABLE[cubeindex];
          if (bits === 0) continue;

          for (let e = 0; e < 12; e += 1) {
            if (!(bits & (1 << e))) continue;
            const [ca, cb] = EDGES[e];
            const [ax, ay, az] = CORNERS[ca];
            const [bx2, by2, bz2] = CORNERS[cb];
            const ia = (cx + ax) + BRICK_SIZE * (cy + ay) + BRICK_SIZE * BRICK_SIZE * (cz + az);
            const ib = (cx + bx2) + BRICK_SIZE * (cy + by2) + BRICK_SIZE * BRICK_SIZE * (cz + bz2);
            const va = cornerValue[ca];
            const vb2 = cornerValue[cb];
            const denom = vb2 - va;
            let mu = Math.abs(denom) > 1e-9 ? (ISO - va) / denom : 0.5;
            mu = mu < 0 ? 0 : mu > 1 ? 1 : mu;

            const px = x0 + cx + ax;
            const py = y0 + cy + ay;
            const pz = z0 + cz + az;
            vx[e] = -1 + 2 * (px + (bx2 - ax) * mu) / n;
            vy[e] = -1 + 2 * (py + (by2 - ay) * mu) / n;
            vz[e] = -1 + 2 * (pz + (bz2 - az) * mu) / n;

            vnx[e] = normals[ia * 3] + (normals[ib * 3] - normals[ia * 3]) * mu;
            vny[e] = normals[ia * 3 + 1] + (normals[ib * 3 + 1] - normals[ia * 3 + 1]) * mu;
            vnz[e] = normals[ia * 3 + 2] + (normals[ib * 3 + 2] - normals[ia * 3 + 2]) * mu;
            const len = Math.hypot(vnx[e], vny[e], vnz[e]) || 1;
            vnx[e] /= len;
            vny[e] /= len;
            vnz[e] /= len;

            vr[e] = colors[ia * 3] + (colors[ib * 3] - colors[ia * 3]) * mu;
            vg[e] = colors[ia * 3 + 1] + (colors[ib * 3 + 1] - colors[ia * 3 + 1]) * mu;
            vb[e] = colors[ia * 3 + 2] + (colors[ib * 3 + 2] - colors[ia * 3 + 2]) * mu;
          }

          const base = cubeindex * 16;
          for (let t = 0; t < 16; t += 3) {
            const e0 = TRI_TABLE[base + t];
            if (e0 < 0) break;
            const e1 = TRI_TABLE[base + t + 1];
            const e2 = TRI_TABLE[base + t + 2];
            positions.push(vx[e0], vy[e0], vz[e0], vx[e1], vy[e1], vz[e1], vx[e2], vy[e2], vz[e2]);
            outNormals.push(
              vnx[e0], vny[e0], vnz[e0],
              vnx[e1], vny[e1], vnz[e1],
              vnx[e2], vny[e2], vnz[e2],
            );
            outColors.push(
              vr[e0], vg[e0], vb[e0],
              vr[e1], vg[e1], vb[e1],
              vr[e2], vg[e2], vb[e2],
            );
          }
        }
      }
    }

    if (!positions.length) return null;
    return {
      positions: new Float32Array(positions),
      normals: new Float32Array(outNormals),
      colors: new Float32Array(outColors),
      triangles: positions.length / 9,
    };
  }

  rebuildAll() {
    const started = performance.now();
    this.bricks.clear();
    const n = this.grid.bricksPerAxis;
    let triangles = 0;
    for (let bz = 0; bz < n; bz += 1) {
      for (let by = 0; by < n; by += 1) {
        for (let bx = 0; bx < n; bx += 1) {
          const mesh = this.polygonizeBrick(bx, by, bz);
          if (mesh) {
            this.bricks.set(this.key(bx, by, bz), mesh);
            triangles += mesh.triangles;
          }
        }
      }
    }
    this.merge();
    this.stats.polygonised += 1;
    this.stats.triangles = triangles;
    this.stats.ms += performance.now() - started;
    return triangles;
  }

  rebuildBricks(list) {
    const started = performance.now();
    for (const { bx, by, bz } of list) {
      const key = this.key(bx, by, bz);
      const mesh = this.polygonizeBrick(bx, by, bz);
      if (mesh) this.bricks.set(key, mesh);
      else this.bricks.delete(key);
    }
    this.merge();
    this.stats.polygonised += 1;
    this.stats.ms += performance.now() - started;
    return this.stats.triangles;
  }

  merge() {
    let triangles = 0;
    for (const mesh of this.bricks.values()) triangles += mesh.triangles;
    const vertices = triangles * 3;
    const positions = new Float32Array(vertices * 3);
    const normals = new Float32Array(vertices * 3);
    const colors = new Float32Array(vertices * 3);
    let offset = 0;
    for (const mesh of this.bricks.values()) {
      positions.set(mesh.positions, offset);
      normals.set(mesh.normals, offset);
      colors.set(mesh.colors, offset);
      offset += mesh.positions.length;
    }

    const geometry = new THREE.BufferGeometry();
    geometry.setAttribute('position', new THREE.BufferAttribute(positions, 3));
    geometry.setAttribute('normal', new THREE.BufferAttribute(normals, 3));
    geometry.setAttribute('color', new THREE.BufferAttribute(colors, 3));
    geometry.setDrawRange(0, vertices);
    geometry.computeBoundingSphere();
    geometry.computeBoundingBox();

    if (this.field.geometry) this.field.geometry.dispose();
    this.field.geometry = geometry;
    this.field.count = vertices;
    this.geometry = geometry;
    this.stats.triangles = triangles;
    this.stats.merges += 1;
    return triangles;
  }
}
