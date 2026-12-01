import * as THREE from 'three';

// Conservative world-space bounds of one operation. The field kernels are
// bounded: outside `reach` a stamp contributes exactly zero. Bounds therefore
// have to cover the kernel tail, not the visual radius, or a brick on the edge
// of an edit would be skipped and the surface would be cut at the brick border.
//
// `op-bounds` is deliberately dependency-free (three only). Both the brick
// engine and the legacy sparse field use it, and keeping it here avoids an
// import cycle through clay.js.

export function matrixScale(matrix) {
  const scale = new THREE.Vector3();
  matrix.decompose(new THREE.Vector3(), new THREE.Quaternion(), scale);
  return Math.max(Math.abs(scale.x), Math.abs(scale.y), Math.abs(scale.z)) || 1;
}

function expandByLocalBox(box, frame, w, h, d) {
  for (const x of [-w / 2, w / 2]) {
    for (const y of [-h / 2, h / 2]) {
      for (const z of [-d / 2, d / 2]) {
        box.expandByPoint(new THREE.Vector3(x, y, z).applyMatrix4(frame));
      }
    }
  }
}

export function opBounds(op) {
  const frame = op.frame || new THREE.Matrix4();
  const scale = matrixScale(frame);
  const radius = (op.radius || 0) * scale;
  const box = new THREE.Box3();
  const center = op.center ? op.center.clone() : new THREE.Vector3();
  box.expandByPoint(center.clone().applyMatrix4(frame));

  if (op.type === 'tube' && op.points?.length) {
    for (const point of op.points) box.expandByPoint(point.clone().applyMatrix4(frame));
  } else if (op.type === 'lathe' && op.profile?.length) {
    for (const row of op.profile) {
      for (let i = 0; i < 8; i += 1) {
        const angle = (i / 8) * Math.PI * 2;
        box.expandByPoint(new THREE.Vector3(Math.cos(angle) * row.r, row.y, Math.sin(angle) * row.r).applyMatrix4(frame));
      }
    }
  } else if (op.type === 'torus') {
    const major = (op.majorRadius || 0.18) * scale;
    for (let i = 0; i < 16; i += 1) {
      const angle = (i / 16) * Math.PI * 2;
      box.expandByPoint(new THREE.Vector3(Math.cos(angle) * major, 0, Math.sin(angle) * major).applyMatrix4(frame));
    }
  } else if ((op.type === 'panel' || op.type === 'box') && op.size) {
    expandByLocalBox(box, frame, op.size.w, op.size.h, op.size.d);
  } else if ((op.type === 'capsule' || op.type === 'cylinder') && op.height) {
    // Swept primitives run along local Y for `height`.
    expandByLocalBox(box, frame, radius * 2, op.height, radius * 2);
  }

  // Kernel tail: the amplitude profile reaches ~1.35x the visual radius before
  // it is clamped to zero. `studs` sit on the face and are inside this margin;
  // `slots` are inside the box. A tube with ribs can bulge a little further,
  // hence the extra 0.15.
  const tail = radius * (op.type === 'tube' ? 1.75 : 1.6);
  box.expandByScalar(tail + 1e-4);

  // Degenerate bounds (a point) still need a non-empty box for traversal.
  if (box.isEmpty()) box.expandByPoint(center.clone().applyMatrix4(frame));
  return box;
}

// A cheap, stable fingerprint of everything that changes the field. Frame is
// included because moving a primitive must invalidate its cached bricks;
// presentation-only fields (name, group, glow, color picker focus) are not.
const FIELD_KEYS = [
  'type', 'mode', 'sign', 'color', 'radius', 'height', 'bevel', 'hardness',
  'strengthFactor', 'blend', 'curve', 'flatness', 'majorRadius', 'minorRadius',
  'size', 'center', 'points', 'profile', 'ribs', 'pipe', 'ends', 'slots',
  'studs', 'thickness', 'depth', 'angle', 'axis', 'target', 'offset',
];

function round(value) {
  if (typeof value !== 'number' || !Number.isFinite(value)) return value;
  return Math.round(value * 1e6) / 1e6;
}

function encode(value, depth = 0) {
  if (value == null) return 'null';
  if (typeof value === 'number') return String(round(value));
  if (typeof value === 'string' || typeof value === 'boolean') return JSON.stringify(value);
  if (depth > 4) return '…';
  if (Array.isArray(value)) return `[${value.map((item) => encode(item, depth + 1)).join(',')}]`;
  if (value.isMatrix4) return `m[${value.elements.map(round).join(',')}]`;
  if (value.isVector3) return `v[${round(value.x)},${round(value.y)},${round(value.z)}]`;
  if (value.isEuler) return `e[${round(value.x)},${round(value.y)},${round(value.z)},${value.order || 'XYZ'}]`;
  if (typeof value === 'object') {
    const keys = Object.keys(value).sort();
    return `{${keys.map((key) => `${key}:${encode(value[key], depth + 1)}`).join(',')}}`;
  }
  return String(value);
}

export function opFingerprint(op) {
  if (!op) return 'null';
  const parts = [op.id || '', op.type || ''];
  for (const key of FIELD_KEYS) {
    if (op[key] !== undefined) parts.push(`${key}=${encode(op[key])}`);
  }
  parts.push(`frame=${encode(op.frame || new THREE.Matrix4())}`);
  return parts.join('|');
}

// Operations that read the accumulated field instead of producing an isolated
// contribution. They cannot be evaluated brick-by-brick without a full field,
// so the engine reports them and the caller falls back to the dense replay.
const NON_SEPARABLE = new Set(['smooth', 'warp', 'flatten', 'inflate', 'buildup', 'paint', 'gouge']);

export function isSeparable(op) {
  return !NON_SEPARABLE.has(op.type);
}
