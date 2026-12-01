// Автоскин существа — вторая половина конструктора из POSE_LAB.
//
// Граф суставов задаёт анатомию, но набор капсул читается как механизм из
// деталей. Здесь рёбра графа сливаются smooth-min полем, marching cubes даёт
// одну оболочку, сглаживание Таубина снимает лестницу, а каждая вершина получает
// веса к трём ближайшим звеньям. Именно этого недоставало гиббону 02: конечности
// не сливались с корпусом, а пальцы и лента висели в воздухе.
//
// Отличие от POSE_LAB: цвет зон берётся из того же спека, а скин умеет
// поворачивать ветку (`poseCreatureSkin`) и возвращаться в исходную позу —
// это нужно, чтобы проверить объём под углом 60°.
import * as THREE from 'three';
import { MarchingCubes } from 'three/examples/jsm/objects/MarchingCubes.js';
import { mergeVertices } from 'three/examples/jsm/utils/BufferGeometryUtils.js';

const UP = new THREE.Vector3(0, 1, 0);
const tmp = new THREE.Vector3();
const tmp2 = new THREE.Vector3();

export const SKIN_DEFAULTS = { resolution: 96, blend: 0.018, smooth: 2, minCell: 0.008, weld: 1e-5 };

function smoothMin(a, b, k) {
  const h = Math.max(k - Math.abs(a - b), 0) / k;
  return Math.min(a, b) - h * h * k * 0.25;
}

function primitives(spec, blend) {
  const nodes = spec.nodes;
  const byId = new Map(nodes.map((n) => [n.id, n]));
  const out = [];
  for (const n of nodes) {
    if (!n.body) continue;
    const centre = new THREE.Vector3(...n.p);
    if (!n.parent) {
      const kind = n.shape === 'sphere' ? 'sphere' : 'box';
      const radius = n.r;
      const half = new THREE.Vector3(n.r * n.sx, n.r, n.r * n.sz);
      out.push({
        index: out.length, id: n.id, kind, centre, half, radius,
        q: new THREE.Quaternion(), blend: Math.min(...half.toArray()) * blend + 1e-4,
        bounds: new THREE.Box3().setFromCenterAndSize(centre, half.clone().multiplyScalar(2)),
      });
      continue;
    }
    const parent = byId.get(n.parent);
    const a = new THREE.Vector3(...parent.p);
    const dir = centre.clone().sub(a);
    const length = dir.length();
    if (length < 1e-5) continue;
    dir.normalize();
    const r1 = n.r;
    const r0 = n.shape === 'capsule' ? Math.min(parent.r, r1 * 1.5) : r1;
    const kind = n.shape === 'box' ? 'box' : n.shape === 'sphere' ? 'sphere' : 'capsule';
    const radius = kind === 'sphere' ? r1 : Math.max(r0, r1);
    const q = new THREE.Quaternion().setFromUnitVectors(UP, dir);
    const half = kind === 'box'
      ? new THREE.Vector3(radius * n.sx, length / 2, radius * n.sz)
      : new THREE.Vector3(Math.min(radius, length / 2), length / 2, Math.min(radius, length / 2));
    const bounds = new THREE.Box3().setFromPoints([a, centre]);
    bounds.expandByScalar(kind === 'box' ? Math.max(half.x, half.z) : radius);
    out.push({
      index: out.length, id: n.id, kind, centre, start: a,
      end: centre.clone(), dir, length, r0, r1, q, half, radius,
      blend: Math.min(Math.max(r0, r1), 0.12) * blend * 2 + 1e-4,
      bounds,
    });
  }
  return out;
}

const inverses = new WeakMap();
function qInv(p) {
  let q = inverses.get(p);
  if (!q) { q = p.q.clone().invert(); inverses.set(p, q); }
  return q;
}

// Знак здесь отрицательный внутри: в поле MarchingCubes изоповерхность 0,
// и сглаженное объединение считается по -distance.
function distance(p, point) {
  if (p.kind === 'sphere') return point.distanceTo(p.centre) - p.radius;
  if (p.kind === 'capsule') {
    tmp.copy(point).sub(p.start);
    const t = THREE.MathUtils.clamp(tmp.dot(p.dir) / p.length, 0, 1);
    tmp2.copy(p.start).addScaledVector(p.dir, t * p.length);
    return point.distanceTo(tmp2) - (p.r0 + (p.r1 - p.r0) * t);
  }
  tmp.copy(point).sub(p.centre).applyQuaternion(qInv(p));
  const dx = Math.abs(tmp.x) - p.half.x;
  const dy = Math.abs(tmp.y) - p.half.y;
  const dz = Math.abs(tmp.z) - p.half.z;
  const outside = Math.hypot(Math.max(dx, 0), Math.max(dy, 0), Math.max(dz, 0));
  const inside = Math.min(Math.max(dx, Math.max(dy, dz)), 0);
  return outside + inside;
}

function taubin(geometry, iterations) {
  if (!iterations || !geometry.index) return;
  const index = geometry.index.array;
  const pos = geometry.attributes.position.array;
  const count = pos.length / 3;
  const neighbours = Array.from({ length: count }, () => new Set());
  for (let i = 0; i < index.length; i += 3) {
    const a = index[i]; const b = index[i + 1]; const c = index[i + 2];
    neighbours[a].add(b).add(c);
    neighbours[b].add(a).add(c);
    neighbours[c].add(a).add(b);
  }
  const next = new Float32Array(pos.length);
  const pass = (lambda) => {
    for (let v = 0; v < count; v += 1) {
      const ns = neighbours[v];
      if (!ns.size) {
        next[v * 3] = pos[v * 3]; next[v * 3 + 1] = pos[v * 3 + 1]; next[v * 3 + 2] = pos[v * 3 + 2];
        continue;
      }
      let x = 0; let y = 0; let z = 0;
      for (const nb of ns) { x += pos[nb * 3]; y += pos[nb * 3 + 1]; z += pos[nb * 3 + 2]; }
      const k = 1 / ns.size;
      next[v * 3] = pos[v * 3] + lambda * (x * k - pos[v * 3]);
      next[v * 3 + 1] = pos[v * 3 + 1] + lambda * (y * k - pos[v * 3 + 1]);
      next[v * 3 + 2] = pos[v * 3 + 2] + lambda * (z * k - pos[v * 3 + 2]);
    }
    pos.set(next);
  };
  for (let i = 0; i < iterations; i += 1) { pass(0.5); pass(-0.53); }
  geometry.attributes.position.needsUpdate = true;
  geometry.computeVertexNormals();
}

export function buildCreatureSkin(spec, options = {}) {
  const s = { ...SKIN_DEFAULTS, ...options };
  const prims = primitives(spec, s.blend);
  if (!prims.length) return null;
  const parts = spec.nodes.filter((n) => n.body);

  // Мазки лепки привязаны к звену: комок живёт в локальных координатах кости.
  const indexOf = new Map(parts.map((n, i) => [n.id, i]));
  const carves = [];
  for (const b of spec.sculpt ?? []) {
    const i = indexOf.get(b.part);
    if (i === undefined) continue;
    const origin = parts[i].p;
    const centre = new THREE.Vector3(...origin).add(new THREE.Vector3(...b.p));
    const prim = {
      index: i, id: b.part, kind: 'sphere', centre, radius: b.r,
      blend: b.r * s.blend * 2 + 1e-4,
      bounds: new THREE.Box3().setFromCenterAndSize(centre, new THREE.Vector3(b.r * 2, b.r * 2, b.r * 2)),
    };
    if (b.k > 0) prims.push(prim); else carves.push(prim);
  }

  const bounds = new THREE.Box3();
  for (const p of prims) bounds.union(p.bounds);
  const margin = Math.max(0.05, ...prims.map((p) => p.blend * 2));
  bounds.expandByScalar(margin);
  const size = bounds.getSize(new THREE.Vector3());
  const maxDim = Math.max(size.x, size.y, size.z);
  const cell = Math.max(s.minCell, maxDim / (s.resolution - 4));
  const n = Math.min(s.resolution, Math.ceil(maxDim / cell) + 4);
  const origin = bounds.getCenter(new THREE.Vector3()).addScalar(-(n / 2) * cell);

  const material = options.material || new THREE.MeshStandardMaterial({
    color: '#ffffff', vertexColors: true, roughness: 0.56, metalness: 0.08,
  });
  const mc = new MarchingCubes(n, material, false, false, 260000);
  mc.isolation = 0;
  const field = mc.field;
  field.fill(-margin);
  const point = new THREE.Vector3();
  const layer = n * n;
  const stamp = (p, carve) => {
    const pad = p.blend * 2 + cell;
    const lo = p.bounds.min.clone().addScalar(-pad).sub(origin).divideScalar(cell).floor().clampScalar(1, n - 2);
    const hi = p.bounds.max.clone().addScalar(pad).sub(origin).divideScalar(cell).ceil().clampScalar(1, n - 2);
    for (let z = lo.z; z <= hi.z; z += 1) {
      for (let y = lo.y; y <= hi.y; y += 1) {
        for (let x = lo.x; x <= hi.x; x += 1) {
          point.set(origin.x + x * cell, origin.y + y * cell, origin.z + z * cell);
          const i = z * layer + y * n + x;
          const d = distance(p, point);
          const current = -field[i];
          const value = current >= margin ? d : smoothMin(current, d, p.blend);
          field[i] = -(carve ? -smoothMin(-current, -d, p.blend) : value);
        }
      }
    }
  };
  for (const p of prims) stamp(p, false);
  for (const p of carves) stamp(p, true);
  mc.update();

  const count = mc.count;
  const positions = new Float32Array(count * 3);
  for (let i = 0; i < count * 3; i += 3) {
    positions[i] = origin.x + (mc.positionArray[i] + 1) * (n / 2) * cell;
    positions[i + 1] = origin.y + (mc.positionArray[i + 1] + 1) * (n / 2) * cell;
    positions[i + 2] = origin.z + (mc.positionArray[i + 2] + 1) * (n / 2) * cell;
  }
  mc.geometry.dispose();
  let geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.BufferAttribute(positions, 3));
  geometry = mergeVertices(geometry, cell * s.weld);
  taubin(geometry, Math.round(s.smooth));
  geometry.computeVertexNormals();

  // Веса по трём ближайшим звеньям: на стыке плеча и корпуса вершина слушается
  // обоих, а не резко перескакивает с одной кости на другую.
  const vertexCount = geometry.attributes.position.count;
  const skinIndex = new Uint16Array(vertexCount * 4);
  const skinWeight = new Float32Array(vertexCount * 4);
  const dominant = new Uint16Array(vertexCount);
  const pos = geometry.attributes.position;
  for (let v = 0; v < vertexCount; v += 1) {
    point.fromBufferAttribute(pos, v);
    const near = [];
    for (const p of prims) {
      if (!p.bounds.containsPoint(point) && p.bounds.distanceToPoint(point) > p.blend * 3) continue;
      near.push([distance(p, point), p.index]);
    }
    if (!near.length) for (const p of prims) near.push([distance(p, point), p.index]);
    near.sort((a, b) => a[0] - b[0]);
    const chosen = near.slice(0, 3);
    const base = chosen[0][0];
    let total = 0;
    const weights = chosen.map(([d]) => {
      const w = 1 / Math.pow(Math.max(d - base, 0) + 0.012, 2);
      total += w;
      return w;
    });
    chosen.forEach(([, index], k) => {
      skinIndex[v * 4 + k] = index;
      skinWeight[v * 4 + k] = weights[k] / total;
    });
    dominant[v] = chosen[0][1];
  }
  geometry.setAttribute('skinIndex', new THREE.BufferAttribute(skinIndex, 4));
  geometry.setAttribute('skinWeight', new THREE.BufferAttribute(skinWeight, 4));
  geometry.setAttribute('color', new THREE.BufferAttribute(new Float32Array(vertexCount * 3).fill(1), 3));

  const bones = parts.map((part) => {
    const bone = new THREE.Bone();
    bone.name = part.id;
    bone.position.set(...part.p);
    return bone;
  });
  const root = new THREE.Group();
  root.name = 'CreatureSkeleton';
  root.add(...bones);
  const mesh = new THREE.SkinnedMesh(geometry, material);
  mesh.name = `${spec.name} · скин`;
  mesh.add(root);
  mesh.bind(new THREE.Skeleton(bones));
  mesh.castShadow = true;
  mesh.receiveShadow = true;
  mesh.frustumCulled = false;
  mesh.raycast = () => {}; // скин не перехватывает перо: лепка идёт по полю

  const skin = {
    mesh, bones, partIds: parts.map((n) => n.id), dominant,
    triangles: count / 3, cell, resolution: n, settings: s,
    partIndex: indexOf,
    rest: bones.map((b) => ({ p: b.position.clone(), q: b.quaternion.clone() })),
  };
  paintCreatureSkin(skin, spec);
  return skin;
}

export function paintCreatureSkin(skin, spec) {
  const colors = skin.mesh.geometry.attributes.color;
  const byId = new Map(spec.nodes.map((n) => [n.id, n]));
  const c = new THREE.Color();
  for (let v = 0; v < colors.count; v += 1) {
    const part = byId.get(skin.partIds[skin.dominant[v]]);
    c.set(part?.color || '#cdd0cb');
    colors.setXYZ(v, c.r, c.g, c.b);
  }
  colors.needsUpdate = true;
}

function rotateBranchOnSkin(skin, spec, id, degrees, axis) {
  const descendants = [id];
  for (let i = 0; i < descendants.length; i += 1) {
    for (const n of spec.nodes) if (n.parent === descendants[i]) descendants.push(n.id);
  }
  const indices = descendants.map((nid) => skin.partIndex.get(nid)).filter((i) => i !== undefined);
  if (!indices.length || Math.abs(degrees) < 1e-6) return;
  // Поворот идёт от родителя к потомку: опора ветки уже сдвинута предыдущим
  // суставом, поэтому child вращается вокруг СВОЕЙ текущей головы.
  const pivot = skin.bones[skin.partIndex.get(id)].position.clone();
  const q = new THREE.Quaternion().setFromAxisAngle(
    new THREE.Vector3(...axis).normalize(), (degrees * Math.PI) / 180);
  for (const i of indices) {
    const bone = skin.bones[i];
    bone.position.sub(pivot).applyQuaternion(q).add(pivot);
    bone.quaternion.premultiply(q);
  }
}

// Поза теперь живёт в спецификации и переживает пересборку скина. Порядок
// обхода — порядок узлов: родитель раньше потомка, как в `pose-lab-ragdoll`.
export function applyCreaturePose(skin, spec) {
  if (!skin) return skin;
  resetCreatureSkin(skin);
  const pose = spec?.pose || {};
  for (const n of spec.nodes) {
    const joint = pose[n.id];
    if (!joint || !joint.degrees) continue;
    rotateBranchOnSkin(skin, spec, n.id, joint.degrees, joint.axis || [0, 0, 1]);
  }
  return skin;
}

export function poseCreatureSkin(skin, spec, id, degrees, axis = [0, 0, 1]) {
  if (!spec) return skin;
  spec.pose = spec.pose || {};
  if (Math.abs(degrees) < 1e-6) delete spec.pose[id];
  else spec.pose[id] = { axis: [...axis], degrees };
  return applyCreaturePose(skin, spec);
}

// Мазок и механическая деталь, приписанные кости, живут в её локальных
// координатах. Без этого операция остаётся в пространстве узла и «отстаёт»
// от конечности при первом же повороте скелета.
export function attachSculptToBone(skin, spec, op) {
  if (!skin || !op || op.sculptLocal) return op;
  const source = op.center || op.points?.[0];
  if (!source) return op;
  const centre = source.isVector3 ? source.clone() : new THREE.Vector3(...source);
  let best = 0;
  let bestDistance = Infinity;
  skin.rest.forEach((rest, i) => {
    const d = rest.p.distanceTo(centre);
    if (d < bestDistance) { bestDistance = d; best = i; }
  });
  const rest = skin.rest[best];
  const inverse = rest.q.clone().invert();
  const local = (v) => v.clone().sub(rest.p).applyQuaternion(inverse).toArray();
  op.bone = skin.partIds[best];
  op.boneHint = spec?.nodes.find((n) => n.id === op.bone)?.label || '';
  op.sculptLocal = local(centre);
  if (op.points) op.sculptPoints = op.points.map((p) => local(p.isVector3 ? p : new THREE.Vector3(...p)));
  return op;
}

export function reposeSculptOps(node, spec) {
  const skin = node?.creatureSkin;
  if (!skin || !spec) return 0;
  let moved = 0;
  for (const op of node.ops) {
    if (!op.bone || !op.sculptLocal) continue;
    const i = skin.partIndex.get(op.bone);
    if (i === undefined) continue;
    const bone = skin.bones[i];
    const place = (coords) => new THREE.Vector3(...coords).applyQuaternion(bone.quaternion).add(bone.position);
    const world = place(op.sculptLocal);
    if (op.center) {
      if (op.center.isVector3) op.center.copy(world);
      else op.center = world.toArray();
    }
    if (op.points && op.sculptPoints) {
      op.points = op.points.map((p, k) => place(op.sculptPoints[k]));
    }
    moved += 1;
  }
  return moved;
}

export function resetCreatureSkin(skin) {
  if (!skin) return;
  skin.bones.forEach((bone, i) => {
    bone.position.copy(skin.rest[i].p);
    bone.quaternion.copy(skin.rest[i].q);
  });
}

export function disposeCreatureSkin(skin) {
  if (!skin) return;
  skin.mesh.geometry.dispose();
  skin.mesh.material.dispose?.();
  skin.mesh.skeleton?.dispose?.();
  skin.mesh.parent?.remove(skin.mesh);
}

function metricsFrom(index, pos, normals) {
  const edges = new Map();
  let volume = 0;
  let inverted = 0;
  let nan = 0;
  const a = new THREE.Vector3();
  const b = new THREE.Vector3();
  const c = new THREE.Vector3();
  const ab = new THREE.Vector3();
  const ac = new THREE.Vector3();
  const normal = new THREE.Vector3();
  const vertexNormal = new THREE.Vector3();
  for (let i = 0; i < pos.length; i += 1) if (!Number.isFinite(pos[i])) nan += 1;
  for (let i = 0; i < index.length; i += 3) {
    const ia = index[i]; const ib = index[i + 1]; const ic = index[i + 2];
    for (const [u, v] of [[ia, ib], [ib, ic], [ic, ia]]) {
      const key = u < v ? `${u}:${v}` : `${v}:${u}`;
      edges.set(key, (edges.get(key) || 0) + 1);
    }
    a.fromArray(pos, ia * 3); b.fromArray(pos, ib * 3); c.fromArray(pos, ic * 3);
    ab.copy(b).sub(a); ac.copy(c).sub(a);
    normal.crossVectors(ab, ac);
    volume += a.dot(normal) / 6;
    // Инверсия — расхождение сгладкой нормалью. Центр масс здесь
    // не годится: у изогнутого существа половина граней смотрит «назад».
    if (normals) {
      vertexNormal.fromArray(normals, ia * 3);
      if (normal.dot(vertexNormal) < 0) inverted += 1;
    }
  }
  let open = 0;
  for (const count of edges.values()) if (count !== 2) open += 1;
  return { open, inverted, volume, nan, triangles: index.length / 3, vertices: pos.length / 3 };
}

export function skinMetrics(skin) {
  return metricsFrom(skin.mesh.geometry.index.array, skin.mesh.geometry.attributes.position.array, skin.mesh.geometry.attributes.normal.array);
}

// Объём после позы: вершины считаются через skinMatrix, а не по rest-geometry.
export function posedMetrics(skin) {
  const mesh = skin.mesh;
  mesh.updateMatrixWorld(true);
  const geometry = mesh.geometry;
  const index = geometry.index.array;
  const pos = geometry.attributes.position.array;
  const restNormals = geometry.attributes.normal.array;
  const skinIndex = geometry.attributes.skinIndex.array;
  const skinWeight = geometry.attributes.skinWeight.array;
  const matrices = skin.bones.map((bone, i) =>
    new THREE.Matrix4().multiplyMatrices(bone.matrixWorld, mesh.skeleton.boneInverses[i]));
  const out = new Float32Array(pos.length);
  const outNormals = new Float32Array(restNormals.length);
  const rotations = matrices.map((m) => new THREE.Matrix3().setFromMatrix4(m));
  const src = new THREE.Vector3();
  const acc = new THREE.Vector3();
  const part = new THREE.Vector3();
  const nAcc = new THREE.Vector3();
  const nPart = new THREE.Vector3();
  for (let v = 0; v < pos.length / 3; v += 1) {
    src.fromArray(pos, v * 3);
    acc.set(0, 0, 0);
    nAcc.set(0, 0, 0);
    for (let k = 0; k < 4; k += 1) {
      const w = skinWeight[v * 4 + k];
      if (!w) continue;
      const boneIndex = skinIndex[v * 4 + k];
      part.copy(src).applyMatrix4(matrices[boneIndex]).multiplyScalar(w);
      acc.add(part);
      nPart.fromArray(restNormals, v * 3).applyMatrix3(rotations[boneIndex]).multiplyScalar(w);
      nAcc.add(nPart);
    }
    acc.toArray(out, v * 3);
    nAcc.normalize().toArray(outNormals, v * 3);
  }
  return metricsFrom(index, out, outNormals);
}
