// Конструктор существ — второй способ автора после лепки.
//
// В POSE_LAB (src/ragdoll-builder.js) фигура задаётся не списком форм, а
// ГРАФОМ: узел = сустав, ребро = жёсткое звено. Скин строится по звеньям,
// мазки лепки привязываются к ближайшему звену, поэтому поза не ломает форму.
// Наш старый стек примитивов такой связи не имел: 87 деталей жили в координатах
// узла и позирование означало перепечатывать координаты. Здесь форматспеков
// совместим с `pose-lab-ragdoll`, а `buildCreatureOps` превращает граф в наш
// неразрушающий стек, где каждый оп pomнит свой `bone` — будущую привязку.
import * as THREE from 'three';

export const CREATURE_FORMAT = 'pose-lab-ragdoll';
export const SHAPES = { capsule: 'Капсула', box: 'Блок', sphere: 'Шар' };
export const JOINTS = { ball: 'Шаровой', hinge: 'Шарнир', stiff: 'Почти жёсткий' };

const round4 = (v) => Math.round(v * 1e4) / 1e4;
const ID = /^[a-zA-Z][a-zA-Z0-9_]*$/;

export function node(id, parent, p, r, options = {}) {
  return {
    id, label: '', parent, p: p.map(round4), r,
    shape: 'capsule', body: true, joint: 'ball', limit: 60,
    hingeAxis: 'x', hingeMin: -90, hingeMax: 90,
    sx: 1, sz: 1, color: '', ...options,
  };
}

export function mirrorId(id) {
  if (id.endsWith('L')) return `${id.slice(0, -1)}R`;
  if (id.endsWith('R')) return `${id.slice(0, -1)}L`;
  return null;
}

function side(sign, base) {
  return `${base}${sign < 0 ? 'L' : 'R'}`;
}

export function validateSpec(spec) {
  if (spec?.format !== CREATURE_FORMAT || spec.version !== 1
      || !Array.isArray(spec.nodes) || spec.nodes.length < 2 || spec.nodes.length > 96) {
    throw new Error('Некорректное существо: нужно от 2 до 96 узлов');
  }
  const ids = new Set();
  let bodies = 0;
  for (const n of spec.nodes) {
    if (!ID.test(n.id) || ids.has(n.id)) throw new Error(`Некорректный или повторный ID узла: ${n.id}`);
    if (n.parent === null ? n.id !== 'pelvis' : !ids.has(n.parent)) {
      throw new Error(`Родитель должен быть раньше потомка: ${n.id}`);
    }
    if (!Array.isArray(n.p) || n.p.length !== 3 || !n.p.every((v) => Number.isFinite(v) && Math.abs(v) <= 6)) {
      throw new Error(`Положение узла вне сцены: ${n.id}`);
    }
    if (!(n.r >= 0.004 && n.r <= 0.8)) throw new Error(`Некорректный радиус: ${n.id}`);
    if (!SHAPES[n.shape] || !JOINTS[n.joint] || typeof n.body !== 'boolean') {
      throw new Error(`Некорректная форма или сустав: ${n.id}`);
    }
    if (n.body) bodies += 1;
    ids.add(n.id);
  }
  if (bodies > 64) throw new Error('Не больше 64 звеньев в одном существе');
  return spec;
}

// Порядок «родитель раньше потомка» важен и для ребер графа, и для скина.
export function normalizeSpec(input) {
  const raw = Array.isArray(input?.nodes) ? input.nodes : [];
  const byId = new Map();
  for (const n of raw) if (n && typeof n.id === 'string') byId.set(n.id, n);
  const ordered = [];
  const visit = (n, depth = 0) => {
    if (!n || ordered.includes(n) || depth > 80) return;
    const parent = n.parent && byId.get(n.parent);
    if (parent) visit(parent, depth + 1);
    ordered.push(n);
  };
  for (const n of byId.values()) visit(n);
  const nodes = ordered.map((n) => {
    const d = node(n.id, n.parent || null,
      Array.isArray(n.p) ? n.p.map(Number) : [0, 0, 0], Number(n.r) || 0.05);
    for (const key of ['label', 'shape', 'joint', 'hingeAxis', 'color', 'group']) {
      if (typeof n[key] === 'string') d[key] = n[key];
    }
    for (const key of ['limit', 'hingeMin', 'hingeMax', 'sx', 'sz']) {
      if (Number.isFinite(Number(n[key]))) d[key] = Number(n[key]);
    }
    if (typeof n.body === 'boolean') d.body = n.body;
    if (d.id === 'pelvis') { d.parent = null; d.body = true; }
    d.r = Math.max(0.004, Math.min(0.8, d.r));
    d.sx = Math.max(0.15, Math.min(4, d.sx));
    d.sz = Math.max(0.15, Math.min(4, d.sz));
    if (!SHAPES[d.shape]) d.shape = 'capsule';
    if (!JOINTS[d.joint]) d.joint = 'ball';
    if (!['x', 'z'].includes(d.hingeAxis)) d.hingeAxis = 'x';
    return d;
  });
  return {
    format: CREATURE_FORMAT,
    version: 1,
    name: String(input?.name ?? 'Существо').slice(0, 80) || 'Существо',
    skin: input?.skin ? { ...input.skin } : undefined,
    // Поза — часть документа, а не временное состояние ползунка.
    pose: input?.pose
      ? Object.fromEntries(Object.entries(input.pose)
        .filter(([, v]) => v && Number.isFinite(Number(v.degrees)))
        .map(([k, v]) => [k, {
          axis: Array.isArray(v.axis) && v.axis.length === 3 ? v.axis.map(Number) : [0, 0, 1],
          degrees: Number(v.degrees),
        }]))
      : undefined,
    nodes,
  };
}

export function descendants(spec, id) {
  const out = [id];
  for (let i = 0; i < out.length; i += 1) {
    for (const n of spec.nodes) if (n.parent === out[i]) out.push(n.id);
  }
  return out;
}

export function scaleSpec(spec, k) {
  for (const n of spec.nodes) { n.p = n.p.map((v) => round4(v * k)); n.r = round4(n.r * k); }
  return spec;
}

export function stretchBranch(spec, id, k) {
  const start = spec.nodes.find((n) => n.id === id);
  if (!start) return spec;
  const base = spec.nodes.find((n) => n.id === start.parent)?.p ?? start.p;
  for (const nid of descendants(spec, id)) {
    const n = spec.nodes.find((x) => x.id === nid);
    n.p = n.p.map((v, i) => round4((v - base[i]) * k + base[i]));
  }
  return spec;
}

export function rotateBranch(spec, id, pivot, degrees, axis = [1, 0, 0]) {
  const q = new THREE.Quaternion().setFromAxisAngle(new THREE.Vector3(...axis), degrees * Math.PI / 180);
  const c = new THREE.Vector3(...pivot);
  for (const nid of descendants(spec, id)) {
    const n = spec.nodes.find((x) => x.id === nid);
    n.p = new THREE.Vector3(...n.p).sub(c).applyQuaternion(q).add(c).toArray().map(round4);
  }
  return spec;
}

export function groundSpec(spec) {
  const low = Math.min(...spec.nodes.map((n) => n.p[1] - n.r));
  if (Math.abs(low) > 1e-4) for (const n of spec.nodes) n.p[1] = round4(n.p[1] - low);
  return spec;
}

export function symmetrize(spec, from = 'L') {
  const to = from === 'L' ? 'R' : 'L';
  spec.nodes = spec.nodes.filter((n) => !n.id.endsWith(to)
    || !spec.nodes.some((x) => x.id === n.id.slice(0, -1) + from));
  const copies = [];
  for (const n of spec.nodes) {
    if (!n.id.endsWith(from)) continue;
    const twin = { ...n, p: [...n.p], id: n.id.slice(0, -1) + to };
    twin.p[0] = -twin.p[0];
    if (n.parent?.endsWith(from)) twin.parent = n.parent.slice(0, -1) + to;
    copies.push(twin);
  }
  spec.nodes.push(...copies);
  return normalizeSpec(spec);
}

function rng(seed) {
  let a = seed >>> 0;
  return () => {
    a += 0x6d2b79f5;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

export function addTail(spec, { length = 0.6, segments = 4, radius = 0.04, lift = 0.06, from = 'pelvis' } = {}) {
  let parent = from;
  const root = spec.nodes.find((n) => n.id === from);
  for (let i = 1; i <= segments; i += 1) {
    const id = `tail${i}`;
    spec.nodes.push(node(id, parent,
      [0, root.p[1] + lift * i, root.p[2] - (length / segments) * i],
      radius * (1 - 0.45 * i / segments), { limit: 30, label: `Хвост ${i}` }));
    parent = id;
  }
  return spec;
}

export function addHorns(spec, size = 1) {
  const head = spec.nodes.find((n) => n.id === 'head');
  if (!head) return spec;
  for (const s of [-1, 1]) {
    const base = [s * head.r * 0.6, head.p[1] + head.r * 0.7, head.p[2] - 0.02];
    spec.nodes.push(node(side(s, 'hornBase'), 'head', base, 0.02 * size, { body: false }));
    spec.nodes.push(node(side(s, 'horn'), side(s, 'hornBase'),
      [base[0] + s * 0.09 * size, base[1] + 0.12 * size, base[2] - 0.05 * size],
      0.012 * size, { joint: 'stiff', label: s < 0 ? 'Левый рог' : 'Правый рог' }));
  }
  return spec;
}

export function addEars(spec, size = 1) {
  const head = spec.nodes.find((n) => n.id === 'head');
  if (!head) return spec;
  for (const s of [-1, 1]) {
    spec.nodes.push(node(side(s, 'earBase'), 'head',
      [s * head.r * 0.7, head.p[1] + head.r * 0.4, head.p[2] - 0.02], 0.02, { body: false }));
    spec.nodes.push(node(side(s, 'ear'), side(s, 'earBase'),
      [s * head.r * 1.15, head.p[1] + head.r * 1.5 * size, head.p[2] - 0.03],
      0.025 * size, { shape: 'box', sx: 0.4, sz: 1.3, label: s < 0 ? 'Левое ухо' : 'Правое ухо' }));
  }
  return spec;
}

// Четвероногий基础: голова впереди (+Z), таза сзади. `frontDrop` удлиняет
// передние лапы — это и есть «гиббон»: плечи выше головы, рука длиннее ноги.
function quadruped({
  name = 'Существо', length = 0.75, legHeight = 0.45, thick = 1,
  neckRise = 0.25, neckLength = 0.25, headLength = 0.25,
  splay = 0, tail = 0.6, tailSegments = 4, snout = 1, frontDrop = 0,
} = {}) {
  const y = legHeight;
  const z = length / 2;
  const nodes = [
    node('pelvis', null, [0, y + 0.05, -z], 0.11 * thick,
      { shape: 'box', sx: 1.1, sz: 1.1, label: 'Таз', group: 'корпус' }),
    node('chest', 'pelvis', [0, y + 0.08, z], 0.13 * thick,
      { shape: 'box', sx: 1, sz: 1.15, limit: 25, label: 'Корпус', group: 'корпус' }),
    node('neck', 'chest', [0, y + 0.08 + neckRise, z + neckLength * 0.55], 0.06 * thick,
      { limit: 45, label: 'Шея', group: 'голова' }),
    node('head', 'neck', [0, y + 0.06 + neckRise, z + neckLength * 0.55 + headLength],
      0.075 * thick * snout, { shape: 'box', sx: 1.05, sz: 0.95, limit: 40, label: 'Голова', group: 'голова' }),
  ];
  for (const [front, parent, zz] of [[true, 'chest', z - 0.04], [false, 'pelvis', -z + 0.02]]) {
    for (const s of [-1, 1]) {
      const x = s * (0.09 * thick + splay);
      const pre = front ? 'front' : 'back';
      const L = s < 0 ? 'Левая' : 'Правая';
      const which = front ? 'передняя' : 'задняя';
      const top = [s * 0.09 * thick, y, zz];
      const mid = [x + s * splay * 0.6, y * (front ? 0.44 : 0.55), zz + (front ? -0.03 : 0.06)];
      const low = [x + s * splay * 0.8, front ? 0.04 - frontDrop : 0.14, zz + (front ? 0.01 : -0.05)];
      const toe = [x + s * splay * 0.8, front ? 0.025 - frontDrop : 0.025, zz + (front ? 0.07 : 0.01)];
      nodes.push(
        node(side(s, `${pre}Hip`), parent, top, 0.06 * thick, { body: false }),
        node(side(s, `${pre}Upper`), side(s, `${pre}Hip`), mid, 0.048 * thick,
          { limit: 70, label: `${L} ${which} лапа · верх`, group: front ? 'рука' : 'нога' }),
        node(side(s, `${pre}Lower`), side(s, `${pre}Upper`), low, 0.034 * thick,
          { joint: 'hinge', hingeMin: front ? -20 : -140, hingeMax: front ? 140 : 20,
            label: `${L} ${which} лапа · низ`, group: front ? 'рука' : 'нога' }),
        node(side(s, `${pre}Paw`), side(s, `${pre}Lower`), toe, 0.03 * thick,
          { shape: 'box', sx: 1.2, sz: 0.6, limit: 40, label: `${L} ${which} лапа · стопа`, group: front ? 'рука' : 'нога' }),
      );
    }
  }
  const spec = { format: CREATURE_FORMAT, version: 1, name, nodes };
  if (tail) addTail(spec, { length: tail, segments: tailSegments, radius: 0.04 * thick, lift: 0.06 });
  return spec;
}

function biped({ name = 'Человек', height = 1.7, thick = 1, head = 1, arm = 1 } = {}) {
  const y = height * 0.52;
  const nodes = [
    node('pelvis', null, [0, y, 0], 0.11 * thick, { shape: 'box', sx: 1.15, sz: 1, label: 'Таз', group: 'корпус' }),
    node('spine', 'pelvis', [0, y + height * 0.15, 0], 0.1 * thick, { label: 'Поясница', group: 'корпус' }),
    node('chest', 'spine', [0, y + height * 0.3, 0], 0.14 * thick, { shape: 'box', sx: 1.2, sz: 1, label: 'Грудь', group: 'корпус' }),
    node('neck', 'chest', [0, y + height * 0.41, 0], 0.045 * thick, { label: 'Шея', group: 'голова' }),
    node('head', 'neck', [0, y + height * 0.49, 0], 0.095 * thick * head,
      { shape: 'box', sx: 1, sz: 1.1, label: 'Голова', group: 'голова' }),
  ];
  for (const s of [-1, 1]) {
    const sh = [s * 0.18 * thick, y + height * 0.28, 0];
    const el = [s * 0.3 * thick * arm, y + height * 0.12, 0];
    const wr = [s * 0.36 * thick * arm, y - height * 0.02, 0];
    nodes.push(
      node(side(s, 'shoulder'), 'chest', sh, 0.055 * thick, { body: false }),
      node(side(s, 'upperArm'), side(s, 'shoulder'), el, 0.045 * thick, { label: `${s < 0 ? 'Левая' : 'Правая'} рука · верх`, group: 'рука' }),
      node(side(s, 'forearm'), side(s, 'upperArm'), wr, 0.035 * thick, { joint: 'hinge', label: `${s < 0 ? 'Левое' : 'Правое'} предплечье`, group: 'рука' }),
      node(side(s, 'hand'), side(s, 'forearm'), [wr[0], wr[1] - 0.12, wr[2]], 0.035 * thick,
        { shape: 'box', sz: 1.25, label: `${s < 0 ? 'Левая' : 'Правая'} кисть`, group: 'рука' }),
      node(side(s, 'thigh'), 'pelvis', [s * 0.08 * thick, y - height * 0.12, 0], 0.06 * thick, { label: `${s < 0 ? 'Левая' : 'Правая'} нога · бедро`, group: 'нога' }),
      node(side(s, 'shin'), side(s, 'thigh'), [s * 0.09 * thick, height * 0.25, 0], 0.045 * thick, { joint: 'hinge', label: `${s < 0 ? 'Левая' : 'Правая'} голень`, group: 'нога' }),
      node(side(s, 'foot'), side(s, 'shin'), [s * 0.09 * thick, 0.04, 0.1], 0.04 * thick,
        { shape: 'box', sz: 1.6, label: `${s < 0 ? 'Левая' : 'Правая'} стопа`, group: 'нога' }),
    );
  }
  return normalizeSpec({ format: CREATURE_FORMAT, version: 1, name, nodes });
}

function spider({ name = 'Паук', legs = 8, body = 0.16 } = {}) {
  const nodes = [
    node('pelvis', null, [0, 0.32, 0.05], body, { shape: 'sphere', label: 'Головогрудь', group: 'корпус' }),
    node('abdomenBase', 'pelvis', [0, 0.33, -body * 0.9], 0.08, { body: false }),
    node('abdomen', 'abdomenBase', [0, 0.36, -body * 2.6], body * 1.15,
      { shape: 'sphere', label: 'Брюшко', group: 'корпус' }),
  ];
  for (let i = 0; i < legs; i += 1) {
    const s = i < legs / 2 ? -1 : 1;
    const k = i % (legs / 2);
    const angle = ((-50 + (k * 100) / (legs / 2 - 1)) * Math.PI) / 180;
    const dir = [s * Math.cos(angle), 0, Math.sin(angle)];
    const at = (r, y) => [dir[0] * r, y, 0.05 + dir[2] * r];
    const id = `leg${k + 1}`;
    nodes.push(
      node(side(s, `${id}Base`), 'pelvis', at(body * 0.9, 0.32), 0.035, { body: false }),
      node(side(s, `${id}Femur`), side(s, `${id}Base`), at(body + 0.24, 0.5), 0.03,
        { label: `Лапа ${k + 1} · бедро`, group: 'нога' }),
      node(side(s, `${id}Tibia`), side(s, `${id}Femur`), at(body + 0.42, 0.2), 0.022,
        { joint: 'hinge', label: `Лапа ${k + 1} · голень`, group: 'нога' }),
      node(side(s, `${id}Tarsus`), side(s, `${id}Tibia`), at(body + 0.5, 0.02), 0.012,
        { label: `Лапа ${k + 1} · коготь`, group: 'нога' }),
    );
  }
  return normalizeSpec({ format: CREATURE_FORMAT, version: 1, name, nodes });
}

function octopus({ name = 'Спрут', arms = 8, segments = 5 } = {}) {
  const nodes = [
    node('pelvis', null, [0, 0.62, 0], 0.2, { shape: 'sphere', label: 'Мантия', group: 'корпус' }),
    node('head', 'pelvis', [0, 0.98, -0.06], 0.17, { shape: 'sphere', label: 'Голова', group: 'голова' }),
  ];
  for (let i = 0; i < arms; i += 1) {
    const a = (i * Math.PI * 2) / arms + Math.PI / arms;
    const base = `arm${i + 1}Base`;
    nodes.push(node(base, 'pelvis', [Math.cos(a) * 0.16, 0.5, Math.sin(a) * 0.16], 0.06, { body: false }));
    let parent = base;
    for (let j = 1; j <= segments; j += 1) {
      const r = 0.16 + j * 0.15;
      const id = `arm${i + 1}_${j}`;
      nodes.push(node(id, parent, [Math.cos(a) * r, Math.max(0.04, 0.5 - j * 0.11), Math.sin(a) * r],
        Math.max(0.012, 0.055 - j * 0.009), { label: `Щупальце ${i + 1} · ${j}`, group: 'рука' }));
      parent = id;
    }
  }
  return normalizeSpec({ format: CREATURE_FORMAT, version: 1, name, nodes });
}

function snake({ name = 'Змея', segments = 10, length = 2, radius = 0.06 } = {}) {
  const nodes = [node('pelvis', null, [0, radius, 0], radius * 1.1, { label: 'Тело', group: 'корпус' })];
  let parent = 'pelvis';
  for (let i = 1; i <= segments; i += 1) {
    const id = `body${i}`;
    nodes.push(node(id, parent, [0, radius, -(i * length) / segments / 2], radius * (1 - 0.55 * i / segments),
      { label: `Звено ${i}`, group: 'корпус' }));
    parent = id;
  }
  nodes.push(node('neck', 'pelvis', [0, radius * 1.2, length / segments], radius * 0.95, { label: 'Шея', group: 'голова' }));
  nodes.push(node('head', 'neck', [0, radius * 1.3, (length / segments) * 1.8], radius * 1.25,
    { shape: 'box', sx: 1.2, sz: 0.7, label: 'Голова', group: 'голова' }));
  return normalizeSpec({ format: CREATURE_FORMAT, version: 1, name, nodes });
}

// Берём базовый план, then bolt on heads/legs/horns. Один seed — одно существо.
export function weirdCreature(seed = 1) {
  const r = rng(seed);
  const pick = (list) => list[Math.floor(r() * list.length)];
  const base = pick(['quadruped', 'biped', 'spider', 'octopus', 'snake']);
  let spec;
  if (base === 'quadruped') spec = quadruped({
    name: '', length: 0.5 + r() * 1, legHeight: 0.3 + r() * 0.7,
    thick: 0.6 + r() * 1.4, neckRise: r() * 0.5, neckLength: 0.1 + r() * 0.5,
    headLength: 0.15 + r() * 0.4, splay: r() * 0.2, tail: r() * 1.4,
    tailSegments: 2 + Math.floor(r() * 6), frontDrop: r() * 0.18,
  });
  else if (base === 'biped') spec = biped({ name: '', height: 1.1 + r() * 1.2, thick: 0.7 + r() * 0.8, head: 0.7 + r() * 1.1, arm: 0.7 + r() * 0.9 });
  else if (base === 'spider') spec = spider({ name: '', legs: pick([4, 6, 8, 10]), body: 0.1 + r() * 0.2 });
  else if (base === 'octopus') spec = octopus({ name: '', arms: pick([6, 8, 10]), segments: 3 + Math.floor(r() * 4) });
  else spec = snake({ name: '', segments: 6 + Math.floor(r() * 10), length: 1.5 + r() * 2 });
  if (r() < 0.4) addEars(spec, 0.6 + r() * 1.6);
  if (r() < 0.35) addHorns(spec, 0.6 + r() * 1.6);
  if (r() < 0.3 && !spec.nodes.some((n) => n.id === 'tail1')) {
    addTail(spec, { length: 0.4 + r() * 1.4, segments: 2 + Math.floor(r() * 6) });
  }
  spec = normalizeSpec(spec);
  spec.name = `Странное существо №${seed}`;
  return groundSpec(spec);
}

export const TEMPLATES = {
  human: { name: 'Человек', make: () => biped({ name: 'Человек' }) },
  quadruped: { name: 'Зверь', make: () => quadruped({ name: 'Зверь' }) },
  gibbon: {
    name: 'Мех-гиббон',
    make: () => quadruped({
      name: 'Мех-гиббон', length: 0.85, legHeight: 0.62, thick: 1.8,
      neckRise: 0.02, neckLength: 0.16, headLength: 0.26,
      splay: 0.06, tail: 0.35, tailSegments: 3, snout: 0.85, frontDrop: 0.12,
    }),
  },
  spider: { name: 'Паук', make: () => spider({ name: 'Паук' }) },
  octopus: { name: 'Спрут', make: () => octopus({ name: 'Спрут' }) },
  snake: { name: 'Змея', make: () => snake({ name: 'Змея' }) },
  weird: { name: 'Странное', make: () => weirdCreature(7) },
};

const KINDS = [
  ['gibbon', /гиббон|gibbon|мех[ -]?гиббон/],
  ['spider', /паук|spider/],
  ['octopus', /спрут|осьминог|octopus|кальмар/],
  ['snake', /змея|змей|snake|червь/],
  ['human', /человек|human|робот|robot|голем/],
  ['quadruped', /собак|волк|пёс|пес|кошк|звер|quadruped|свин/],
];

// Без сети: шаблон + простые признаки из текста. Полный LLM-парсер остаётся
// в POSE_LAB; здесь достаточно, чтобы конструктор можно было кормить идеей.
export function specFromDescription(text) {
  const t = String(text ?? '').toLowerCase();
  if (/странн|weird|случайн|random|монстр|чудищ/.test(t)) {
    let seed = 0;
    for (const c of t) seed = (seed * 31 + c.charCodeAt(0)) >>> 0;
    return { spec: weirdCreature((seed % 9973) + 1), notes: ['случайное существо'] };
  }
  const key = KINDS.find(([, re]) => re.test(t))?.[0] ?? 'quadruped';
  const spec = TEMPLATES[key].make();
  const notes = [TEMPLATES[key].name];
  if (/огромн|гигант|большой рост|huge|giant/.test(t)) { scaleSpec(spec, 1.3); notes.push('крупнее'); }
  if (/маленьк|крошечн|small|tiny/.test(t)) { scaleSpec(spec, 0.72); notes.push('меньше'); }
  if (/толст|массивн|пузат|fat|bulky/.test(t)) {
    for (const n of spec.nodes) n.r *= 1.22;
    notes.push('массивнее');
  }
  if (/сутул|горб|hunch/.test(t) && spec.nodes.some((n) => n.id === 'chest')) {
    rotateBranch(spec, 'chest', spec.nodes.find((n) => n.id === 'spine' || n.id === 'pelvis').p, 15);
    notes.push('сутулый');
  }
  if (/рог|horn/.test(t)) { addHorns(spec); notes.push('рога'); }
  if (/уш|ear/.test(t)) { addEars(spec); notes.push('уши'); }
  if (/длинн\S* рук|long arms/.test(t)) {
    for (const id of ['frontUpperL', 'frontUpperR', 'upperArmL', 'upperArmR']) stretchBranch(spec, id, 1.3);
    notes.push('длинные руки');
  }
  return { spec: normalizeSpec(spec), notes };
}

// Поза — тоже документ. Углы подобраны под кадры Mech Gibbon: корпус наклонён
// вперёд, плечевая масса выше головы, передние лапы вынесены вперёд.
export const POSE_PRESETS = {
  rest: { name: 'Исходная', pose: {} },
  gibbon: {
    name: 'Гиббон · наклон',
    pose: {
      chest: { axis: [1, 0, 0], degrees: 28 },
      neck: { axis: [1, 0, 0], degrees: -14 },
      head: { axis: [1, 0, 0], degrees: -8 },
      frontUpperL: { axis: [1, 0, 0], degrees: -28 },
      frontUpperR: { axis: [1, 0, 0], degrees: -28 },
      frontLowerL: { axis: [1, 0, 0], degrees: 12 },
      frontLowerR: { axis: [1, 0, 0], degrees: 12 },
      backUpperL: { axis: [1, 0, 0], degrees: 12 },
      backUpperR: { axis: [1, 0, 0], degrees: 12 },
    },
  },
  reach: {
    name: 'Потянуться',
    pose: {
      chest: { axis: [1, 0, 0], degrees: 14 },
      frontUpperL: { axis: [1, 0, 0], degrees: -38 },
      frontUpperR: { axis: [1, 0, 0], degrees: -38 },
      frontLowerL: { axis: [1, 0, 0], degrees: 8 },
      frontLowerR: { axis: [1, 0, 0], degrees: 8 },
    },
  },
};

export const PROPORTIONS = {
  height: { name: 'Рост', apply: (spec, k) => scaleSpec(spec, k) },
  thick: { name: 'Толщина', apply: (spec, k) => { for (const n of spec.nodes) n.r = round4(n.r * k); return spec; } },
  width: { name: 'Ширина', apply: (spec, k) => { for (const n of spec.nodes) n.p[0] = round4(n.p[0] * k); return spec; } },
  head: {
    name: 'Голова',
    apply: (spec, k) => {
      for (const id of descendants(spec, 'head')) {
        const n = spec.nodes.find((x) => x.id === id);
        if (n) n.r = round4(n.r * k);
      }
      return stretchBranch(spec, 'head', k);
    },
  },
  arms: {
    name: 'Руки',
    apply: (spec, k) => {
      for (const id of ['frontUpperL', 'frontUpperR', 'upperArmL', 'upperArmR']) stretchBranch(spec, id, k);
      return spec;
    },
  },
  legs: {
    name: 'Ноги',
    apply: (spec, k) => {
      for (const id of ['backUpperL', 'backUpperR', 'thighL', 'thighR']) stretchBranch(spec, id, k);
      return spec;
    },
  },
};

const PALETTE = {
  'корпус': '#6d2a24',
  'голова': '#cdd0cb',
  'рука': '#cdd0cb',
  'нога': '#cdd0cb',
  'arme': '#cdd0cb',
};
const INK = '#2b2e33';

// Граф → наш неразрушающий стек. Каждый оп pomнит `bone`: это крючок для
// будущей привязки лепки и позы. Тела с `body:false` — только опорные точки.
export function buildCreatureOps(spec, options = {}) {
  const ops = [];
  const byId = new Map(spec.nodes.map((n) => [n.id, n]));
  const parentBody = (n) => {
    let p = byId.get(n.parent);
    while (p && !p.body) p = byId.get(p.parent);
    return p;
  };
  const colorFor = (n) => n.color || (options.monochrome ? INK : (PALETTE[n.group] || '#b9c0c2'));
  let seq = 0;
  const base = options.idPrefix || 'creature';

  for (const n of spec.nodes) {
    if (!n.body) continue;
    seq += 1;
    const id = `${base}-${n.id}-${seq}`;
    const parent = parentBody(n);
    const group = n.group || 'корпус';
    const common = {
      id, type: 'blob', mode: 'union', sign: 1,
      hardness: n.shape === 'box' ? 0.78 : 0.68,
      strengthFactor: 1.05,
      blend: options.blend ?? 18,
      frame: new THREE.Matrix4(),
      color: colorFor(n),
      bone: n.id,
      // Графовые детали помечены: когда включается автоскин, именно их убирают
      // из поля, чтобы тело не собиралось дважды (скин + те же капсулы).
      source: 'graph',
      name: n.label || n.id,
      group,
    };
    if (n.shape === 'sphere' || !parent) {
      ops.push({ ...common, type: 'blob', center: new THREE.Vector3(...n.p), radius: n.r });
      continue;
    }
    const a = new THREE.Vector3(...parent.p);
    const b = new THREE.Vector3(...n.p);
    const dir = b.clone().sub(a);
    const length = dir.length();
    if (n.shape === 'box') {
      const q = new THREE.Quaternion().setFromUnitVectors(new THREE.Vector3(0, 1, 0), dir.clone().normalize());
      // Длинное ребро рёбер графа — это ХРЕБЕТ, а не плита. В POSE_LAB его
      // сглаживал автоскин; у нас скин ещё не построен, и сырой box на 0.95 м
      // давал «стол» с четырьмя ножками (creature-gibbon-01.png). Поэтому длинное
      // звено сначала идёт капсулой, а на конце остаётся блок местной массы.
      if (length > 3.2 * n.r) {
        const spine = {
          ...common, id: `${id}-spine`, type: 'tube',
          points: [a, b], radius: 2 * Math.min(n.r, parent.r),
          profile: [{ t: 0, r: 1 }, { t: 1, r: 1 }],
          flatness: 1, ribs: null, pipe: null,
          ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
          name: `${common.name} · хребет`,
        };
        ops.push(spine);
        ops.push({
          ...common, type: 'box',
          frame: new THREE.Matrix4().makeTranslation(...n.p),
          size: { w: 2 * n.r * n.sx, h: 2 * n.r, d: 2 * n.r * n.sz },
          radius: 0, bevel: 0,
        });
        continue;
      }
      const frame = new THREE.Matrix4().compose(a.clone().add(b).multiplyScalar(0.5), q, new THREE.Vector3(1, 1, 1));
      ops.push({
        ...common, type: 'box', frame,
        size: { w: 2 * n.r * n.sx, h: length + n.r + parent.r, d: 2 * n.r * n.sz },
        radius: 0, bevel: 0,
      });
      continue;
    }
    ops.push({
      ...common, type: 'tube',
      points: [a, b],
      radius: 2 * n.r,
      profile: [{ t: 0, r: 1 }, { t: 1, r: 1 }],
      flatness: 1,
      ribs: null,
      pipe: null,
      ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    });
  }
  return ops;
}

// Скелет для нашего SkeletonRig: узел графа = кость. Пока только описание,
// мутацию сцены делаем отдельным шагом после проверки позы. Функция только описывает кости, без мутации сцены.
export function creatureBones(spec) {
  return spec.nodes.filter((n) => n.body).map((n) => {
    const parent = spec.nodes.find((x) => x.id === n.parent);
    return {
      id: n.id,
      name: n.label || n.id,
      head: [...(parent?.p ?? n.p)],
      tail: [...n.p],
      nodeIds: [],
      limit: n.limit,
      joint: n.joint,
    };
  });
}
