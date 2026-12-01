import * as THREE from 'three';
import { opBounds } from './op-bounds.js';

// A tiny binary AABB tree over SDF edits. Mike Turitzin's engine keeps the same
// structure on both CPU and GPU: it is used to cull edits while evaluating a
// region, to find which bricks an edit touches, and to raycast. We only need
// the CPU side, but the query shape is the same.
//
// Leaves hold up to `LEAF` edits. Splitting is median-of-centroids on the
// longest axis: cheap to build (the stack changes on every stroke sample) and
// good enough for a few hundred edits.

const LEAF = 4;

function centroid(box) {
  return box.getCenter(new THREE.Vector3());
}

export class EditBVH {
  constructor(ops = []) {
    this.ops = [];
    this.nodes = [];
    this.stats = { builds: 0, nodes: 0, queries: 0, tested: 0, returned: 0 };
    this.build(ops);
  }

  build(ops) {
    this.ops = ops.slice();
    this.nodes = [];
    this._flat = [];
    this._boxes = [];
    if (!this.ops.length) {
      this.stats.nodes = 0;
      return this;
    }
    const entries = this.ops.map((op, index) => {
      const box = opBounds(op);
      return { index, box, center: centroid(box) };
    });
    this.root = this.buildNode(entries, 0);
    this.stats.builds += 1;
    this.stats.nodes = this.nodes.length;
    return this;
  }

  buildNode(entries, depth) {
    const box = new THREE.Box3();
    for (const entry of entries) box.union(entry.box);

    const node = {
      box,
      left: -1,
      right: -1,
      start: 0,
      count: 0,
    };
    const id = this.nodes.length;
    this.nodes.push(node);

    if (entries.length <= LEAF || depth > 24) {
      node.start = this.leafStart(entries);
      node.count = entries.length;
      return id;
    }

    const size = box.getSize(new THREE.Vector3());
    const axis = size.x >= size.y && size.x >= size.z ? 'x' : size.y >= size.z ? 'y' : 'z';
    entries.sort((a, b) => a.center[axis] - b.center[axis]);
    const mid = entries.length >> 1;
    node.left = this.buildNode(entries.slice(0, mid), depth + 1);
    node.right = this.buildNode(entries.slice(mid), depth + 1);
    return id;
  }

  // Leaves reference the sorted entry list. We keep one flat array of indices
  // and sort the entries themselves, so a leaf is a contiguous slice.
  leafStart(entries) {
    const start = this._flat.length;
    for (const entry of entries) {
      this._flat.push(entry.index);
      this._boxes.push(entry.box);
    }
    return start;
  }

  query(box, out = []) {
    out.length = 0;
    if (!this.nodes.length || !this._flat) return out;
    this.stats.queries += 1;
    const stack = [0];
    while (stack.length) {
      const node = this.nodes[stack.pop()];
      if (!node.box.intersectsBox(box)) continue;
      if (node.left < 0) {
        for (let i = 0; i < node.count; i += 1) {
          const index = this._flat[node.start + i];
          this.stats.tested += 1;
          if (this._boxes[node.start + i].intersectsBox(box)) {
            out.push(this.ops[index]);
            this.stats.returned += 1;
          }
        }
      } else {
        stack.push(node.left, node.right);
      }
    }
    return out;
  }

  queryIndices(box, out = []) {
    out.length = 0;
    if (!this.nodes.length || !this._flat) return out;
    const stack = [0];
    while (stack.length) {
      const node = this.nodes[stack.pop()];
      if (!node.box.intersectsBox(box)) continue;
      if (node.left < 0) {
        for (let i = 0; i < node.count; i += 1) {
          const index = this._flat[node.start + i];
          if (this._boxes[node.start + i].intersectsBox(box)) out.push(index);
        }
      } else {
        stack.push(node.left, node.right);
      }
    }
    return out;
  }

  // Ray/AABB traversal for pen picking and future GPU-style edit culling.
  // Returns edit indices whose bounds the ray enters within `maxDistance`.
  raycast(origin, direction, maxDistance = Infinity) {
    const hits = [];
    if (!this.nodes.length) return hits;
    const inv = new THREE.Vector3(
      direction.x !== 0 ? 1 / direction.x : Infinity,
      direction.y !== 0 ? 1 / direction.y : Infinity,
      direction.z !== 0 ? 1 / direction.z : Infinity,
    );
    const stack = [0];
    const ray = new THREE.Ray(origin, direction);
    while (stack.length) {
      const node = this.nodes[stack.pop()];
      const point = ray.intersectBox(node.box, new THREE.Vector3());
      if (!point) continue;
      const distance = point.distanceTo(origin);
      if (distance > maxDistance) continue;
      if (node.left < 0) {
        for (let i = 0; i < node.count; i += 1) {
          const index = this._flat[node.start + i];
          const hit = ray.intersectBox(this._boxes[node.start + i], new THREE.Vector3());
          if (hit && hit.distanceTo(origin) <= maxDistance) hits.push(index);
        }
      } else {
        stack.push(node.left, node.right);
      }
    }
    return hits;
  }

  get nodeCount() {
    return this.nodes.length;
  }
}
