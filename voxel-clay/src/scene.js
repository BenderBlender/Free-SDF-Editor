import * as THREE from 'three';
import { GLTFExporter } from 'three/examples/jsm/exporters/GLTFExporter.js';
import { RoundedBoxGeometry } from 'three/examples/jsm/geometries/RoundedBoxGeometry.js';
import { clayMaterial } from './clay.js';
import { SparseBrickField } from './sparse-field.js';
import { contactState } from './contact.js';

let nextId = 1;
export function makeId(prefix = 'n') {
  return `${prefix}${nextId++}`;
}

function sliceToDrawRange(source) {
  const position = source.getAttribute('position');
  if (!position) return null;
  const count = Math.min(position.count, source.drawRange.count);
  if (count <= 0) return null;
  const geometry = new THREE.BufferGeometry();
  for (const [name, attribute] of Object.entries(source.attributes)) {
    if (!attribute || !attribute.array || attribute.isInterleavedBufferAttribute) continue;
    const slice = attribute.array.slice(0, count * attribute.itemSize);
    geometry.setAttribute(name, new THREE.BufferAttribute(slice, attribute.itemSize, attribute.normalized));
  }
  return geometry;
}

// Эмиссия не живет в вершинном цвете: `MeshStandardMaterial` с vertexColors
// освещает всю модель одинаково, и оранжевое ядро превращается в оранжевую
// краску. Свечение — отдельный аддитивный слой над полем. Текстура общая:
// иначе каждый ребилд создавал бы canvas и заново загружал его в GPU.
let glowTexture = null;
function getGlowTexture() {
  if (glowTexture) return glowTexture;
  const canvas = document.createElement('canvas');
  canvas.width = 64;
  canvas.height = 64;
  const ctx = canvas.getContext('2d');
  const gradient = ctx.createRadialGradient(32, 32, 0, 32, 32, 32);
  gradient.addColorStop(0, 'rgba(255,255,255,1)');
  gradient.addColorStop(0.2, 'rgba(255,255,255,0.8)');
  gradient.addColorStop(0.55, 'rgba(255,255,255,0.18)');
  gradient.addColorStop(1, 'rgba(255,255,255,0)');
  ctx.fillStyle = gradient;
  ctx.fillRect(0, 0, 64, 64);
  glowTexture = new THREE.CanvasTexture(canvas);
  glowTexture.colorSpace = THREE.SRGBColorSpace;
  return glowTexture;
}

function frameFrom(position = [0, 0, 0], rotation = [0, 0, 0]) {
  const matrix = new THREE.Matrix4();
  const quaternion = new THREE.Quaternion().setFromEuler(new THREE.Euler(...rotation));
  matrix.compose(new THREE.Vector3(...position), quaternion, new THREE.Vector3(1, 1, 1));
  return matrix;
}

export function blobOp(position, radius, sign = 1, strengthFactor = 1.05) {
  return {
    id: makeId('op'),
    type: 'blob',
    sign,
    center: new THREE.Vector3(),
    radius,
    strengthFactor,
    frame: frameFrom(position),
    pressure: 0.75,
  };
}

// Трубка как сплайн: путь + профиль толщины + сечение + торцы.
// Значения по умолчанию — «универсальная трубка» с наброска: ровный стержень
// по всей длине и небольшие раструбы на концах, которые сразу видно.
export function tubeOp(points, radius = 0.075, options = {}) {
  // Совместимость: раньше третьим аргументом шёл sign.
  const opts = typeof options === 'number' ? {} : options;
  return {
    id: makeId('op'),
    type: 'tube',
    sign: typeof options === 'number' ? options : 1,
    radius,
    strengthFactor: 1.05,
    points: points.map((p) => new THREE.Vector3(...p)),
    // Профиль толщины вдоль длины: доля от радиуса. Пустой = ровная трубка.
    profile: opts.profile ?? null,
    // Сечение: 1 — круг, меньше — сплюснутость (плоская трубка).
    flatness: opts.flatness ?? 1,
    ribs: opts.ribs ? { ...opts.ribs } : null,
    // Прямой трубопровод: отводы вместо сплайна и муфты на стыках.
    pipe: opts.pipe ? { ...opts.pipe } : null,
    ends: opts.ends ? JSON.parse(JSON.stringify(opts.ends)) : { a: { cap: 'round' }, b: { cap: 'round' } },
    frame: new THREE.Matrix4(),
    pressure: 0.75,
  };
}

// Пресеты трубок: то, что художник ставит одной кнопкой, не трогая параметров.
// Каждый обязан вернуть все четыре «языка формы» целиком (profile / flatness /
// ribs / pipe): иначе при переключении остаётся мусор от предыдущего пресета.
export const TUBE_PRESETS = {
  plain: {
    label: 'Трубка',
    hint: 'ровный стержень, скруглённые концы',
    apply: () => ({ profile: null, flatness: 1, ribs: null, pipe: null, ends: { a: { cap: 'round' }, b: { cap: 'round' } } }),
  },
  // Трубопровод: прямые участки, короткие отводы, муфты на стыках. Из этого
  // собирается всё «сантехническое» — каркасы, конечности, рамы.
  pipework: {
    label: 'Труба',
    hint: 'прямые участки, крутые отводы, муфты на стыках',
    apply: () => ({
      profile: null,
      flatness: 1,
      ribs: null,
      pipe: { fillet: 0.055, collar: 0.028, bulge: 0.5, fitting: 'collar' },
      ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    }),
  },
  // Фланцевая труба: та же ломаная, но на стыке плоская плита с шейкой.
  // Это язык биомеханики — «паровая» фигура собирается из таких стыков.
  flanged: {
    label: 'Фланцы',
    hint: 'плоские плиты на стыках, как у парового корпуса',
    apply: () => ({
      profile: null,
      flatness: 1,
      ribs: null,
      pipe: { fillet: 0.055, collar: 0.038, bulge: 0.5, fitting: 'flange' },
      ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    }),
  },
  // Хомуты: узкие ленты по всей длине, а не только на стыках. Для шлангов,
  // которые крепят к раме, и для «рёбер жёсткости» на длинном стержне.
  clamped: {
    label: 'Хомуты',
    hint: 'узкие ленты по всей длине, стыки не толще',
    apply: () => ({
      profile: null,
      flatness: 1,
      ribs: null,
      pipe: { fillet: 0.055, collar: 0.03, bulge: 0.5, fitting: 'clamp', bands: 4 },
      ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    }),
  },
  flare: {
    label: 'Раструбы',
    hint: 'универсальная: расширения на концах, ровная середина',
    apply: () => ({
      profile: [{ t: 0, r: 1.7 }, { t: 0.25, r: 1 }, { t: 0.75, r: 1 }, { t: 1, r: 1.7 }],
      flatness: 1,
      ribs: null,
      pipe: null,
      ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    }),
  },
  pipe: {
    label: 'Патрубок',
    hint: 'плоские торцы под рез, без раструбов',
    apply: () => ({ profile: null, flatness: 1, ribs: null, pipe: null, ends: { a: { cap: 'flat' }, b: { cap: 'flat' } } }),
  },
  ribbed: {
    label: 'Гофра',
    hint: 'гофрированный шланг',
    // Шаг гребня — примерно полдиаметра, как у настоящего шланга. 12 гребней
    // на короткой трубке давали шаг 0.07 при радиусе 0.055: сетка 64 такие
    // гребни уже не разрешает, и гофра читалась зубцами.
    apply: () => ({ profile: null, flatness: 1, ribs: { count: 7, depth: 0.32 }, pipe: null, ends: { a: { cap: 'flat' }, b: { cap: 'flat' } } }),
  },
  flat: {
    label: 'Плоская',
    hint: 'сплюснутая трубка-пластина',
    apply: () => ({ profile: null, flatness: 0.42, ribs: null, pipe: null, ends: { a: { cap: 'flat' }, b: { cap: 'flat' } } }),
  },
  cone: {
    label: 'Конус',
    hint: 'сужается от конца к концу',
    apply: () => ({
      profile: [{ t: 0, r: 2.2 }, { t: 0.35, r: 1.35 }, { t: 1, r: 0.45 }],
      flatness: 1,
      ribs: null,
      pipe: null,
      ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    }),
  },
};

export function latheOp(position, profile, radius = 0.07, rotation = [0, 0, 0], sign = 1) {
  return {
    id: makeId('op'),
    type: 'lathe',
    sign,
    radius,
    strengthFactor: 1.05,
    profile: profile.map((p) => ({ y: p.y, r: p.r })),
    frame: frameFrom(position, rotation),
    pressure: 0.75,
  };
}

export function panelOp(position, size, radius = 0.055, rotation = [0, 0, 0], sign = 1) {
  return {
    id: makeId('op'),
    type: 'panel',
    sign,
    radius,
    strengthFactor: 1,
    size: { ...size },
    frame: frameFrom(position, rotation),
    pressure: 0.7,
  };
}

export function stampOps(kind, position = [0, 0, 0], rotation = [0, 0, 0], scale = 1) {
  const ops = [];
  const rot = rotation;
  if (kind === 'gear') {
    ops.push(latheOp(position, [{ y: -0.12, r: 0.26 }, { y: 0, r: 0.3 }, { y: 0.12, r: 0.26 }], 0.05 * scale, rot));
    for (let i = 0; i < 8; i += 1) {
      const angle = (i / 8) * Math.PI * 2;
      ops.push(blobOp([position[0] + Math.cos(angle) * 0.3 * scale, position[1], position[2] + Math.sin(angle) * 0.3 * scale], 0.055 * scale));
    }
    ops.push(blobOp(position, 0.08 * scale, -1));
  } else if (kind === 'vent') {
    for (let i = 0; i < 5; i += 1) {
      ops.push(panelOp([position[0], position[1] + (i - 2) * 0.09 * scale, position[2]], { w: 0.38 * scale, h: 0.035 * scale, d: 0.06 * scale }, 0.025 * scale, rot));
    }
  } else if (kind === 'rivet') {
    ops.push(blobOp([position[0], position[1], position[2]], 0.09 * scale));
    ops.push(blobOp([position[0], position[1] + 0.05 * scale, position[2]], 0.045 * scale));
  } else if (kind === 'greeble') {
    ops.push(panelOp([position[0], position[1], position[2]], { w: 0.34 * scale, h: 0.18 * scale, d: 0.12 * scale }, 0.035 * scale, rot));
    ops.push(tubeOp([[position[0] - 0.14 * scale, position[1], position[2]], [position[0] + 0.14 * scale, position[1], position[2]]], 0.035 * scale));
  }
  return ops;
}

export class ClayNode {
  constructor(options, material) {
    this.id = options.id || makeId();
    this.name = options.name || 'Узел';
    this.type = options.type || 'clay';
    this.parent = options.parent || null;
    this.children = [];
    this.resolution = options.resolution || 48;
    this.ops = [...(options.ops || [])];
    this.visible = options.visible !== false;
    this.collapsed = false;
    this.boneId = options.boneId || null;
    this.group = new THREE.Group();
    this.group.name = this.name;
    this.group.userData.nodeId = this.id;
    this.group.visible = this.visible;

    this.group.position.fromArray(options.position || [0, 0, 0]);
    this.group.rotation.fromArray([...(options.rotation || [0, 0, 0]), 'XYZ']);
    this.group.scale.fromArray(options.scale || [1, 1, 1]);

    this.material = material;
    this.layers = [{ id: 'base', name: 'Base', visible: true }];
    this.activeLayerId = 'base';
    this.maskOps = [];
    this.sparse = new SparseBrickField(material, {
      bricksPerAxis: 2,
      brickResolution: Math.min(40, Math.max(24, Math.round(this.resolution / 2))),
    });
    this.group.add(this.sparse.group);
    this.maskGroup = new THREE.Group();
    this.maskGroup.name = 'Masks';
    this.group.add(this.maskGroup);
    this.glowGroup = new THREE.Group();
    this.glowGroup.name = 'Glows';
    this.group.add(this.glowGroup);
    this.localGrid = null;
    // Счётчик перестроек: по нему кэш контакта понимает, что меш изменился.
    this.revision = 0;
  }

  get fields() {
    return this.sparse.fields;
  }

  rebuild(showDebug = false, resolutionOverride = null, mode = 'full') {
    // Во время штриха поле считается в понижённом разрешении: 96³ стоит 130 мс,
    // 56³ — около 20 мс, а разница видна только на отпускании, когда приходит
    // полная перестройка. Пользователь чувствует отзывчивость, а не решётку.
    const target = resolutionOverride || this.resolution;
    this.sparse.brickResolution = Math.min(40, Math.max(20, Math.round(target / 2)));
    // The field volume is larger than the node cube (see FIELD_EXTENT), so the
    // grid resolution is scaled up to keep the same voxel density.
    // `mode` говорит, сколько работы реально нужно: 'append' дописывает
    // последний операнд в готовый буфер, 'seal' только запечатывает поле на
    // отпускании, 'full' переигрывает стек с нуля. Разница между первым и
    // последним на штрихе — 188 мс против 9.6 (qa/bench-realistic.mjs).
    this.sparse.rebuild(this.activeOps(), showDebug, Math.max(32, Math.round(target * 1.2)), mode);
    this.revision += 1;
    this.rebuildMaskVisual();
    this.rebuildGlowVisual();
    if (this.onGeometryRebuilt) this.onGeometryRebuilt(this);
  }

  rebuildMaskVisual() {
    for (const child of [...this.maskGroup.children]) {
      child.geometry.dispose();
      child.material.dispose();
      this.maskGroup.remove(child);
    }
    for (const mask of this.maskOps) {
      const geometry = new THREE.SphereGeometry(mask.radius, 12, 8);
      const material = new THREE.MeshBasicMaterial({
        color: mask.sign < 0 ? 0xe8863c : 0x2f6df6,
        wireframe: true,
        transparent: true,
        opacity: 0.32,
      });
      const mesh = new THREE.Mesh(geometry, material);
      mesh.position.copy(mask.center || new THREE.Vector3()).applyMatrix4(mask.frame || new THREE.Matrix4());
      this.maskGroup.add(mesh);
    }
  }

  // Светящиеся маркеры (ядро, глаз, индикаторы) не должны попадать под перо:
  // они висят над полем и перехватили бы клик по самой модели.
  rebuildGlowVisual() {
    for (const child of [...this.glowGroup.children]) {
      child.material.dispose();
      this.glowGroup.remove(child);
    }
    this.glowGroup.visible = !this.ghosted;
    for (const op of this.activeOps()) {
      const glow = op.glow;
      if (!glow || glow.strength === 0) continue;
      const size = Math.max(0.01, glow.size ?? 0.05);
      const color = new THREE.Color(glow.color || op.color || '#ff7a1a');
      const position = new THREE.Vector3().setFromMatrixPosition(op.frame);
      for (const layer of [{ spread: 3.6, alpha: 0.42 }, { spread: 1.3, alpha: 0.95 }]) {
        const sprite = new THREE.Sprite(new THREE.SpriteMaterial({
          map: getGlowTexture(),
          color,
          transparent: true,
          blending: THREE.AdditiveBlending,
          depthWrite: false,
          toneMapped: false,
          opacity: Math.min(1, layer.alpha * (glow.strength ?? 1)),
        }));
        sprite.position.copy(position);
        sprite.scale.set(size * layer.spread, size * layer.spread, 1);
        sprite.raycast = () => {};
        this.glowGroup.add(sprite);
      }
    }
  }

  isMasked(point) {
    for (const mask of this.maskOps) {
      if (mask.sign < 0) continue;
      const center = (mask.center || new THREE.Vector3()).clone().applyMatrix4(mask.frame || new THREE.Matrix4());
      if (point.distanceTo(center) <= mask.radius) return true;
    }
    return false;
  }

  activeOps() {
    // `enabled === false` mutes a primitive without deleting it: the boolean
    // stack has to support "try without this cut" in one click.
    return this.ops.filter((op) => op.enabled !== false
      && (!op.layerId || this.layers?.find((layer) => layer.id === op.layerId)?.visible !== false));
  }

  addOp(op) {
    this.ops.push(op);
    return op;
  }

  worldToLocal(point) {
    this.group.updateWorldMatrix(true, false);
    return this.group.worldToLocal(point.clone());
  }

  localToWorld(point) {
    this.group.updateWorldMatrix(true, false);
    return this.group.localToWorld(point.clone());
  }

  descendants() {
    const result = [];
    const walk = (node) => {
      for (const child of node.children) {
        result.push(child);
        walk(child);
      }
    };
    walk(this);
    return result;
  }

  contains(node) {
    return node === this || this.descendants().includes(node);
  }

  dispose() {
    this.sparse.dispose();
    if (this.localGrid) {
      this.group.remove(this.localGrid);
      this.localGrid.geometry.dispose();
      this.localGrid.material.dispose();
    }
    this.group.removeFromParent();
  }
}

function cloneOp(op, frame) {
  const clone = {
    ...op,
    id: makeId('op'),
    frame: (frame || op.frame).clone(),
  };
  if (op.center) clone.center = op.center.clone();
  if (op.points) clone.points = op.points.map((p) => p.clone());
  if (op.profile) clone.profile = op.profile.map((p) => ({ ...p }));
  if (op.size) clone.size = { ...op.size };
  // Warp vectors: without this, baking or mirroring a node would make two ops
  // share one Vector3, and dragging one would silently move the other.
  if (op.delta) clone.delta = op.delta.clone();
  if (op.axis) clone.axis = op.axis.clone();
  return clone;
}

export class NodeScene {
  constructor(scene3d) {
    this.scene3d = scene3d;
    this.root = new THREE.Group();
    this.root.name = 'Root';
    scene3d.add(this.root);
    this.material = clayMaterial();
    this.nodes = [];
    this.selectedNode = null;
    this.activeNode = null;
    this.activeZone = null;
    this.showDebug = false;
    this.hiddenByZone = [];
    this.hiddenClay = [];
    // Presentation stands, after the VR tutorial: every part in the reference
    // video stands on its own rounded plate, and the variants are lined up on
    // plates side by side. Plates live in their own group so they never end up
    // in the exported mesh and never take a raycast from the brush.
    this.plateGroup = new THREE.Group();
    this.plateGroup.name = 'Plates';
    scene3d.add(this.plateGroup);
    this.plateMaterial = new THREE.MeshStandardMaterial({
      color: 0xd9dee6,
      roughness: 0.72,
      metalness: 0.02,
      transparent: true,
      opacity: 0.96,
    });
    this.platesVisible = false;
    this.plates = new Map();
    // Where the stands rest. Set from the grid in main.js, so the shelf stands
    // on the same floor the user sees instead of hovering above it.
    this.groundY = -0.92;
    this.plateThickness = 0.05;
  }

  createNode(options) {
    // Each node owns its material: entering a zone turns the ancestor chain into
    // a translucent ghost, and a shared material would ghost the whole scene.
    const material = this.material.clone();
    material.name = `clay-${options.name || 'node'}`;
    const node = new ClayNode({ ...options, parent: options.parent || null }, material);
    if (node.parent) node.parent.group.add(node.group);
    else this.root.add(node.group);
    if (node.parent) node.parent.children.push(node);
    this.nodes.push(node);
    node.rebuild(this.showDebug);
    return node;
  }

  // Контакт с остальными деталями. В VR он чувствуется рукой, на плоском
  // экране — нет: деталь, поставленная в плоскости рисования, с одного
  // ракурса выглядит приставленной, а с другого висит в воздухе.
  measureContacts(only = null) {
    // Контакт считается по вершинам поверхности. В объёмном режиме сетки в
    // кадре нет, поэтому её нужно попросить явно — и только здесь.
    for (const node of this.nodes) node.sparse?.ensureMesh?.();
    const nodes = this.nodes.filter((node) => node.fields && node.fields.length);
    const targets = only ? [only] : nodes;
    for (const node of targets) {
      node.contact = node.fields?.length ? contactState(node, nodes) : null;
    }
    return targets;
  }

  // Детали, которые ни к чему не приросли — для дерева и для QA.
  detachedNodes() {
    return this.nodes.filter((node) => node.contact && node.contact.touching === false);
  }

  // Притянуть деталь к ближайшей чужой до касания.
  //
  // В VR зазор закрывают движением руки: глубину видно. Здесь рука глубину не
  // чувствует, поэтому зазор закрывает система — по ближайшей паре вершин.
  // Сдвигается весь узел, форма не меняется: это перемещение, а не лепка.
  snapToNeighbours(node, overlap = 0.02) {
    if (!node?.fields?.length) return null;
    const others = this.nodes.filter((other) => other !== node);
    const state = contactState(node, others);
    if (!state || state.touching || !state.from || !state.to) return null;
    const direction = state.to.clone().sub(state.from);
    const distance = direction.length();
    if (!(distance > overlap)) return null;
    const shift = direction.normalize().multiplyScalar(distance - overlap);
    node.group.position.add(shift);
    node.group.updateMatrixWorld(true);
    // Облако вершин узла переехало — кэш контакта больше не годится.
    node.__contactCloud = null;
    this.measureContacts(node);
    return shift;
  }

  find(id) {
    return this.nodes.find((n) => n.id === id) || null;
  }

  clear() {
    this.clearPlates();
    for (const node of [...this.nodes]) node.dispose();
    this.nodes = [];
    this.selectedNode = null;
    this.activeNode = null;
    this.activeZone = null;
  }

  setSelected(node) {
    this.selectedNode = node;
    if (node) this.activeNode = node;
  }

  setDebug(on) {
    this.showDebug = on;
    for (const node of this.nodes) node.rebuild(on);
  }

  enterZone(node) {
    this.exitZone(true);
    this.activeZone = node;
    this.activeNode = node;
    this.selectedNode = node;

    // Everything outside the zone stays on screen as a translucent ghost. Hiding
    // it (the first attempt) left a floating claw in an empty viewport — exactly
    // the "sculpting blind" the zone is supposed to prevent — and hiding an
    // ancestor hid the zone itself, because visibility is inherited. Ghosts are
    // excluded from raycasting, so the stroke still lands on the zone.
    // Note that the body is not necessarily an ancestor of the detail (the arms
    // are separate branches), so "context" means all clay outside the zone.
    this.hiddenByZone = this.nodes.filter((n) => !node.contains(n) && n.group.visible);
    this.hiddenClay = this.hiddenByZone.filter((n) => n.fields.length);
    for (const other of this.hiddenByZone) {
      if (!other.fields.length) continue; // plain groups carry no geometry
      other.maskGroup.visible = false;
      this.setGhost(other, true);
    }

    const grid = new THREE.GridHelper(2, 20, 0x2f6df6, 0xb6c4dc);
    grid.material.transparent = true;
    grid.material.opacity = 0.45;
    node.group.add(grid);
    node.localGrid = grid;

    if (node.resolution < 64) {
      node.resolution = 64;
      node.rebuild(this.showDebug);
    }
    return node;
  }

  // Translucent pass-through look for context geometry. depthWrite is off so the
  // detail being sculpted stays readable through the ghost.
  setGhost(node, on) {
    node.ghosted = on;
    node.group.traverse((object) => {
      if (!object.isMesh || !object.material) return;
      const material = object.material;
      material.transparent = on;
      material.opacity = on ? 0.18 : 1;
      material.depthWrite = !on;
      material.needsUpdate = true;
    });
  }

  exitZone(silent = false) {
    if (!this.activeZone) return null;
    const zone = this.activeZone;
    if (zone.localGrid) {
      zone.group.remove(zone.localGrid);
      zone.localGrid.geometry.dispose();
      zone.localGrid.material.dispose();
      zone.localGrid = null;
    }
    for (const other of this.hiddenClay || []) {
      other.maskGroup.visible = true;
      this.setGhost(other, false);
    }
    this.hiddenClay = [];
    this.hiddenByZone = [];
    this.activeZone = null;
    if (!silent) this.activeNode = zone.parent || zone;
    return zone;
  }

  bake(node) {
    node.group.updateWorldMatrix(true, true);
    const sources = [node, ...node.descendants()];

    // Baking into the node's own box destroys detail when the node is much
    // bigger than what it contains: an arm group spans ±1 while its claw covers
    // 0.26 of that, so a 48³ grid over the whole box turns a 13k-triangle limb
    // into a 700-triangle twig. Fit the node to the baked content instead and
    // pick a resolution that keeps the finest source voxel size.
    // Snapshot the world matrices before touching the node transform: the
    // children are still parented to it, so re-reading matrixWorld after the
    // rescale would silently shrink everything by the new node scale.
    const sourceWorld = new Map(sources.map((source) => [source, source.group.matrixWorld.clone()]));

    const bounds = new THREE.Box3();
    const probe = new THREE.Vector3();
    for (const source of sources) {
      source.sparse?.ensureMesh?.();
      for (const field of source.fields) {
        field.updateWorldMatrix(true, false);
        const position = field.geometry.getAttribute('position');
        if (!position) continue;
        const count = Math.min(position.count, field.geometry.drawRange.count);
        for (let i = 0; i < count; i += 1) {
          bounds.expandByPoint(probe.fromBufferAttribute(position, i).applyMatrix4(field.matrixWorld));
        }
      }
    }

    const parentWorld = new THREE.Matrix4();
    if (node.parent) {
      node.parent.group.updateWorldMatrix(true, false);
      parentWorld.copy(node.parent.group.matrixWorld);
    }
    const parentScale = new THREE.Vector3().setFromMatrixScale(parentWorld).x || 1;

    let half = 0;
    if (!bounds.isEmpty()) {
      const size = bounds.getSize(new THREE.Vector3());
      half = (Math.max(size.x, size.y, size.z) / 2) * 1.04;
      const centerWorld = bounds.getCenter(new THREE.Vector3());
      const centerLocal = centerWorld.clone().applyMatrix4(parentWorld.clone().invert());
      node.group.position.copy(centerLocal);
      node.group.scale.setScalar(half / parentScale);
      node.group.updateWorldMatrix(true, true);
    }

    const inverse = node.group.matrixWorld.clone().invert();
    const collected = [];
    for (const source of sources) {
      for (const op of source.ops) {
        const frame = inverse.clone().multiply(sourceWorld.get(source)).multiply(op.frame);
        collected.push(cloneOp(op, frame));
      }
    }

    let resolution = Math.max(node.resolution, 48);
    if (half > 0) {
      for (const source of sources) {
        if (!source.fields.length) continue;
        const sourceScale = new THREE.Vector3().setFromMatrixScale(source.group.matrixWorld).x || 1;
        resolution = Math.max(resolution, Math.round((source.resolution * half) / sourceScale));
      }
      resolution = THREE.MathUtils.clamp(resolution, 48, 128);
    }

    for (const child of [...node.children]) {
      child.dispose();
      this.nodes = this.nodes.filter((n) => n !== child);
    }
    node.children = [];
    node.ops = collected;
    node.type = 'baked';
    node.resolution = resolution;
    node.rebuild(this.showDebug);
    return node;
  }

  mirrorX(node) {
    const reflection = new THREE.Matrix4().makeScale(-1, 1, 1);
    const originals = [...node.ops];
    for (const op of originals) {
      node.ops.push(cloneOp(op, reflection.clone().multiply(op.frame)));
    }
    node.rebuild(this.showDebug);
    return node;
  }

  // --- Duplication and the parts lineup ------------------------------------
  // The reference tutorial builds every part on its own stand, duplicates it to
  // try a variant, and ends with the variants lined up side by side. That whole
  // loop needs two things we did not have: copying a node with its children,
  // and a way to lay the copies out.

  uniqueName(base) {
    const name = (base || 'Узел').replace(/ \d+$/, '');
    let index = 2;
    let candidate = `${name} ${index}`;
    while (this.nodes.some((n) => n.name === candidate)) {
      index += 1;
      candidate = `${name} ${index}`;
    }
    return candidate;
  }

  duplicate(node, offset = new THREE.Vector3(0, 0, 1.25)) {
    if (!node) return null;
    // The copy becomes a top-level object carrying the source's world transform.
    // Copying a claw into the same arm would keep it under the arm's transform,
    // and "try a variant" then means fighting the parent to move it out.
    node.group.updateWorldMatrix(true, false);
    const world = new THREE.Vector3();
    const quaternion = new THREE.Quaternion();
    const scale = new THREE.Vector3();
    node.group.matrixWorld.decompose(world, quaternion, scale);
    world.add(offset);
    const euler = new THREE.Euler().setFromQuaternion(quaternion, 'XYZ');
    return this.cloneSubtree(node, null, {
      position: world.toArray(),
      rotation: [euler.x, euler.y, euler.z],
      scale: scale.toArray(),
    });
  }

  // Children keep their local transforms: the copy's group has the same world
  // matrix as the source's group, so the subtree lands in the same shape.
  cloneSubtree(source, parent, transform) {
    const copy = this.createNode({
      name: this.uniqueName(source.name),
      type: source.type,
      parent,
      resolution: source.resolution,
      position: transform.position,
      rotation: transform.rotation,
      scale: transform.scale,
      visible: source.visible,
      ops: source.ops.map((op) => cloneOp(op, op.frame.clone())),
    });
    copy.layers = source.layers.map((layer) => ({ ...layer }));
    copy.activeLayerId = source.activeLayerId;
    copy.maskOps = source.maskOps.map((mask) => ({
      ...mask,
      frame: mask.frame.clone(),
      center: mask.center ? mask.center.clone() : undefined,
    }));
    for (const child of source.children) {
      child.group.updateMatrix();
      const local = child.group.matrix.clone();
      const position = new THREE.Vector3();
      const quaternion = new THREE.Quaternion();
      const scale = new THREE.Vector3();
      local.decompose(position, quaternion, scale);
      const euler = new THREE.Euler().setFromQuaternion(quaternion, 'XYZ');
      this.cloneSubtree(child, copy, {
        position: position.toArray(),
        rotation: [euler.x, euler.y, euler.z],
        scale: scale.toArray(),
      });
    }
    return copy;
  }

  // Name without the trailing " 2", so the variants of one part can be found
  // again: "Клешня L", "Клешня L 2", "Клешня L 3" are the same part tried
  // three ways, and that is what the tutorial lines up.
  static baseName(name) {
    return (name || '').replace(/ \d+$/, '');
  }

  // World-space bounds of everything a node actually renders. Shared by the
  // plates and the lineup so both agree on how big a part is.
  nodeWorldBox(node) {
    if (!node?.fields.length) return null;
    node.group.updateWorldMatrix(true, true);
    node.sparse?.ensureMesh?.();
    const box = new THREE.Box3();
    const probe = new THREE.Vector3();
    for (const field of node.fields) {
      field.updateWorldMatrix(true, false);
      const position = field.geometry.getAttribute('position');
      if (!position) continue;
      const count = Math.min(position.count, field.geometry.drawRange.count);
      for (let i = 0; i < count; i += 1) {
        box.expandByPoint(probe.fromBufferAttribute(position, i).applyMatrix4(field.matrixWorld));
      }
    }
    return box.isEmpty() ? null : box;
  }

  setPlatesVisible(on) {
    this.platesVisible = !!on;
    this.plateGroup.visible = this.platesVisible;
    if (this.platesVisible) this.refreshPlates();
    else this.clearPlates();
  }

  clearPlates() {
    for (const mesh of this.plates.values()) {
      this.plateGroup.remove(mesh);
      mesh.geometry.dispose();
    }
    this.plates.clear();
  }

  refreshPlates() {
    if (!this.platesVisible) return;
    for (const [id, mesh] of [...this.plates]) {
      if (!this.find(id)) {
        this.plateGroup.remove(mesh);
        mesh.geometry.dispose();
        this.plates.delete(id);
      }
    }
    for (const node of this.nodes) this.syncPlate(node);
  }

  syncPlate(node) {
    // One stand per *part*, not per sub-part: plates under every nested piece
    // of an assembled arm stack on top of each other and read as clutter.
    const box = node.parent ? null : this.nodeWorldBox(node);
    if (!box || node.type === 'group') {
      const existing = this.plates.get(node.id);
      if (existing) {
        this.plateGroup.remove(existing);
        existing.geometry.dispose();
        this.plates.delete(node.id);
      }
      return;
    }
    const size = box.getSize(new THREE.Vector3());
    const center = box.getCenter(new THREE.Vector3());
    // A little larger than the part, like the plates in the tutorial: the part
    // has to read as standing on something, not as floating above a shard.
    const width = Math.max(size.x * 1.35, 0.34);
    const depth = Math.max(size.z * 1.35, 0.34);
    let mesh = this.plates.get(node.id);
    if (!mesh) {
      // Rounded like the stands in the tutorial: a sharp-cornered slab reads as
      // a placeholder, a soft-cornered one as part of the presentation.
      mesh = new THREE.Mesh(new RoundedBoxGeometry(1, 1, 1, 3, 0.06), this.plateMaterial);
      mesh.name = `Plate:${node.name}`;
      mesh.receiveShadow = true;
      this.plateGroup.add(mesh);
      this.plates.set(node.id, mesh);
    }
    // The stand goes under the part and never sinks below the floor: a slab
    // half-buried in the grid looks like a mistake, not like a stand.
    const thickness = Math.max(this.plateThickness, Math.min(0.12, box.min.y - this.groundY));
    mesh.scale.set(width, thickness, depth);
    mesh.position.set(center.x, box.min.y - thickness * 0.5 + 0.004, center.z);
  }

  // Moves a node (with its subtree) to the top level, keeping its world
  // transform. A variant of a claw has to leave the arm to stand in a row, and
  // "leave" means the hierarchy has to let go of it.
  promoteToRoot(node) {
    if (!node || !node.parent) return node;
    node.group.updateWorldMatrix(true, false);
    const world = new THREE.Vector3();
    const quaternion = new THREE.Quaternion();
    const scale = new THREE.Vector3();
    node.group.matrixWorld.decompose(world, quaternion, scale);
    const euler = new THREE.Euler().setFromQuaternion(quaternion, 'XYZ');
    node.parent.children = node.parent.children.filter((child) => child !== node);
    this.root.add(node.group);
    node.parent = null;
    node.group.position.copy(world);
    node.group.rotation.copy(euler);
    node.group.scale.copy(scale);
    return node;
  }

  // Lays the variants of one part out in a row, in front of the model, each
  // standing on the ground — the "shelf" the tutorial ends on. Only the
  // variants move: the assembled figure stays where it is, so the row reads as
  // "this part, tried three ways" instead of as a demolished model.
  lineup(spacing = 0.42) {
    const selected = this.selectedNode;
    if (!selected) return { count: 0 };
    const base = NodeScene.baseName(selected.name);
    // Gather every variant of this part wherever it lives: the original is
    // usually nested (a claw inside an arm) and the copies are top-level, so
    // the row has to pull the nested ones out first. Duplicating also moves the
    // selection to the copy, which is why the selected node cannot be the only
    // starting point here.
    const variants = this.nodes.filter((n) => n.fields.length && NodeScene.baseName(n.name) === base);
    if (variants.length < 2) return { count: variants.length, reason: 'alone' };
    for (const variant of variants) this.promoteToRoot(variant);
    const parts = variants;

    const boxes = parts.map((node) => this.nodeWorldBox(node));
    const widths = boxes.map((box) => (box ? Math.max(box.getSize(new THREE.Vector3()).x, 0.1) : 1));

    // Anchor the shelf in front of everything else, so the row never lands on
    // top of the figure the parts came from.
    const others = new THREE.Box3();
    for (const node of this.nodes) {
      if (parts.includes(node)) continue;
      const box = this.nodeWorldBox(node);
      if (box) others.union(box);
    }
    const anchor = others.isEmpty() ? new THREE.Vector3(0, 0, 0) : others.getCenter(new THREE.Vector3());
    const frontZ = others.isEmpty() ? 2.2 : others.max.z + 1.05;
    const total = widths.reduce((sum, width) => sum + width, 0) + spacing * (parts.length - 1);

    let cursor = anchor.x - total / 2;
    parts.forEach((node, index) => {
      const box = boxes[index];
      const width = widths[index];
      const centerX = cursor + width / 2;
      cursor += width + spacing;
      const lift = box ? (this.groundY + this.plateThickness - box.min.y) : 0;
      node.group.position.set(centerX, node.group.position.y + lift, frontZ);
      node.group.updateWorldMatrix(true, true);
    });
    this.refreshPlates();
    return { count: parts.length, z: Number(frontZ.toFixed(2)) };
  }

  // ---- Отбор вариантов ----------------------------------------------------
  // Идея из исследования «когда рекурсия делает песню лучше»: число проходов
  // почти не помогает, а помогает отбор с откатом по ЗАРАНЕЕ зафиксированной
  // рубрике. Здесь рубрика — не «красиво/некрасиво» (это решает художник), а
  // гигиена формы: масса, плотность деталей, замкнутость, бюджет.
  // Веса зафиксированы и не подстраиваются под вариант, иначе сравнение врёт.
  static RUBRIC = {
    fill: 0.25,
    detail: 0.3,
    watertight: 0.25,
    budget: 0.1,
    symmetry: 0.1,
  };

  variantMetrics(node, budget = 60000) {
    node.sparse?.ensureMesh?.();
    const field = node?.fields?.[0];
    if (!field) return null;
    const geom = field.geometry;
    const position = geom.getAttribute('position');
    if (!position) return null;
    const count = Math.min(position.count, geom.drawRange.count);
    const tris = Math.round(count / 3);
    if (!tris) return null;

    // Занятость считаем в собственной сетке поля (−1…1): 16³ достаточно, чтобы
    // отличить плотную массу от редкой паутины, и стоит доли миллисекунды.
    const N = 16;
    const occupied = new Uint8Array(N * N * N);
    const idx = (x, y, z) => (z * N + y) * N + x;
    const cell = (v) => Math.min(N - 1, Math.max(0, Math.floor(((v + 1) / 2) * N)));
    for (let i = 0; i < count; i += 1) {
      occupied[idx(cell(position.getX(i)), cell(position.getY(i)), cell(position.getZ(i)))] = 1;
    }
    let filled = 0;
    let mirrored = 0;
    for (let z = 0; z < N; z += 1) {
      for (let y = 0; y < N; y += 1) {
        for (let x = 0; x < N; x += 1) {
          const here = occupied[idx(x, y, z)];
          if (here) filled += 1;
          if (here === occupied[idx(N - 1 - x, y, z)]) mirrored += 1;
        }
      }
    }
    const fill = filled / (N * N * N);
    const symmetry = mirrored / (N * N * N);

    // Замкнутость: ребро, встретившееся один раз, — дырка в оболочке.
    const edges = new Map();
    const key = (i) => `${Math.round(position.getX(i) * 1e4)},${Math.round(position.getY(i) * 1e4)},${Math.round(position.getZ(i) * 1e4)}`;
    for (let t = 0; t < count; t += 3) {
      const a = key(t); const b = key(t + 1); const c = key(t + 2);
      for (const [p, q] of [[a, b], [b, c], [c, a]]) {
        const k = p < q ? `${p}|${q}` : `${q}|${p}`;
        edges.set(k, (edges.get(k) || 0) + 1);
      }
    }
    let open = 0;
    for (const n of edges.values()) if (n === 1) open += 1;

    const density = tris / Math.max(filled, 1);
    const metrics = {
      tris,
      fill: +fill.toFixed(3),
      symmetry: +symmetry.toFixed(3),
      open,
      density: +density.toFixed(2),
    };
    // Каждый показатель приводится к 0…1 по фиксированной шкале, а не по
    // максимуму среди вариантов: иначе «лучший из плохих» получал бы 10/10.
    const scoreOf = {
      fill: Math.min(1, fill / 0.18),
      detail: Math.min(1, Math.max(0, (density - 4) / 18)),
      watertight: Math.min(1, Math.max(0, 1 - open / 300)),
      budget: tris <= budget ? 1 : Math.min(1, budget / tris),
      symmetry,
    };
    let total = 0;
    for (const [k, w] of Object.entries(NodeScene.RUBRIC)) total += scoreOf[k] * w;
    return {
      ...metrics,
      budget,
      score: +(total * 10).toFixed(1),
      parts: scoreOf,
    };
  }

  // Варианты одной детали, отсортированные по рубрике. Возвращает и «лидера»
  // (первый), и полный список — протокол отбора должен быть видимым.
  rankVariants(baseName) {
    const variants = this.nodes.filter((n) => n.fields.length && NodeScene.baseName(n.name) === baseName);
    const scored = variants.map((node) => ({ node, metrics: this.variantMetrics(node) }))
      .filter((item) => item.metrics);
    scored.sort((a, b) => b.metrics.score - a.metrics.score);
    return scored;
  }

  exportOBJ() {
    let out = '# Voxel Clay CAD prototype export\n';
    let vertexOffset = 1;

    for (const node of this.nodes) {
      if (!node.fields.length || !node.group.visible) continue;
      // Экспорт — единственное место, где сетка обязательна: в кадре её нет.
      node.sparse?.ensureMesh?.();
      node.group.updateWorldMatrix(true, true);

      for (const field of node.fields) {
        field.updateWorldMatrix(true, false);
        const position = field.geometry.getAttribute('position');
        if (!position) continue;
        const count = Math.min(position.count, field.geometry.drawRange.count);
        const point = new THREE.Vector3();

        for (let i = 0; i < count; i += 1) {
          point.fromBufferAttribute(position, i).applyMatrix4(field.matrixWorld);
          out += `v ${point.x.toFixed(5)} ${point.y.toFixed(5)} ${point.z.toFixed(5)}\n`;
        }
        for (let i = 0; i < count; i += 3) {
          out += `f ${vertexOffset + i} ${vertexOffset + i + 1} ${vertexOffset + i + 2}\n`;
        }
        vertexOffset += count;
      }
    }
    return out;
  }

  // Marching cubes allocates a fixed vertex buffer and limits the visible part
  // with drawRange, so a naive export would ship thousands of unused triangles
  // sitting at the origin. Every export path slices the buffers to the range.
  async exportGLB() {
    const group = new THREE.Group();
    for (const node of this.nodes) {
      if (!node.fields.length || !node.group.visible) continue;
      node.sparse?.ensureMesh?.();
      node.group.updateWorldMatrix(true, true);
      for (const field of node.fields) {
        field.updateWorldMatrix(true, false);
        const geometry = sliceToDrawRange(field.geometry);
        if (!geometry) continue;
        const material = new THREE.MeshStandardMaterial({
          color: 0xffffff,
          vertexColors: geometry.getAttribute('color') !== undefined,
          roughness: 0.68,
          metalness: 0.04,
        });
        const mesh = new THREE.Mesh(geometry, material);
        mesh.name = node.name;
        field.matrixWorld.decompose(mesh.position, mesh.quaternion, mesh.scale);
        group.add(mesh);
      }
    }
    if (!group.children.length) return null;
    const exporter = new GLTFExporter();
    return exporter.parseAsync(group, { binary: true });
  }

  serialize() {
    return {
      version: 2,
      nextId,
      nodes: this.nodes.map((node) => ({
        id: node.id,
        parentId: node.parent ? node.parent.id : null,
        name: node.name,
        type: node.type,
        resolution: node.resolution,
        visible: node.visible,
        boneId: node.boneId,
        layers: node.layers,
        activeLayerId: node.activeLayerId,
        maskOps: node.maskOps.map((mask) => ({
          ...mask,
          frame: mask.frame.toArray(),
          center: mask.center ? mask.center.toArray() : undefined,
        })),
        position: node.group.position.toArray(),
        rotation: [node.group.rotation.x, node.group.rotation.y, node.group.rotation.z],
        scale: node.group.scale.toArray(),
        ops: node.ops.map((op) => ({
          ...op,
          frame: op.frame.toArray(),
          center: op.center ? op.center.toArray() : undefined,
          points: op.points ? op.points.map((p) => p.toArray()) : undefined,
          // Vector3 has no toJSON in three, so a spread would leave a plain
          // {x,y,z} that the reviver (which expects an array) turns into NaN.
          delta: op.delta ? op.delta.toArray() : undefined,
          axis: op.axis ? op.axis.toArray() : undefined,
        })),
      })),
    };
  }

  deserialize(data, preferredSelectionId = null) {
    // Captured before clear(): clear() drops the selection, and undo/redo must
    // not move the user to another node.
    const keepId = preferredSelectionId ?? this.selectedNode?.id ?? null;
    this.clear();
    nextId = data.nextId || 1;

    for (const item of data.nodes) {
      const parent = item.parentId ? this.find(item.parentId) : null;
      // Warp ops carry a drag vector and a twist axis. Both are Vector3 in the
      // kernel and both are called as methods (.length(), .clone()), so they
      // have to be revived — a plain {x,y,z} from JSON throws on the first undo.
      // Accept both shapes: older snapshots stored the plain object.
      const vec = (value) => {
        if (!value) return undefined;
        if (Array.isArray(value)) return new THREE.Vector3().fromArray(value);
        if (typeof value.x === 'number') return new THREE.Vector3(value.x, value.y, value.z);
        return undefined;
      };
      const revive = (op) => ({
        ...op,
        frame: new THREE.Matrix4().fromArray(op.frame),
        center: op.center ? new THREE.Vector3().fromArray(op.center) : undefined,
        points: op.points ? op.points.map((p) => new THREE.Vector3().fromArray(p)) : undefined,
        delta: vec(op.delta),
        axis: vec(op.axis),
      });
      const ops = (item.ops || []).map(revive);
      const maskOps = (item.maskOps || []).map(revive);
      const node = this.createNode({ ...item, parent, ops });
      node.layers = item.layers?.length ? item.layers : [{ id: 'base', name: 'Base', visible: true }];
      node.activeLayerId = item.activeLayerId || node.layers[0].id;
      node.maskOps = maskOps;
      node.group.visible = item.visible !== false;
      node.rebuild(this.showDebug);
    }

    // Keep the user's selection across undo/redo: deserialize recreates every
    // node object, so falling back to "the first zone" silently moved the
    // properties panel to another node after each undo.
    const keep = keepId;
    this.selectedNode = this.nodes.find((n) => n.id === keep)
      || this.nodes.find((n) => n.type === 'zone')
      || this.nodes[0]
      || null;
    this.activeNode = this.selectedNode;
  }

  seed() {
    const torso = this.createNode({
      name: 'Корпус',
      type: 'clay',
      position: [0, 0.12, 0],
      scale: [0.82, 0.82, 0.82],
      resolution: 80,
      // Keep the body at ~±0.75 of the node field: the outer cell layer of the
      // marching-cubes grid is not polygonised (a shape touching ±1 gets sliced
      // into an open rim), and the rest of the box is headroom for the brush.
      ops: [
        blobOp([0, -0.035, 0], 0.46),
        blobOp([0, 0.33, 0], 0.32),
        blobOp([0, -0.37, 0], 0.26),
        latheOp([0, 0.48, 0], [{ y: -0.11, r: 0.14 }, { y: 0.07, r: 0.18 }, { y: 0.15, r: 0.1 }], 0.105),
      ],
    });

    // A head with a visor and two antennae: without it the blockout reads as a
    // potato with limbs. The neck lathe above ends at the head's base, so the
    // two parts overlap instead of floating apart.
    const head = this.createNode({
      name: 'Голова',
      type: 'clay',
      parent: torso,
      position: [0, 0.67, 0],
      scale: [0.34, 0.34, 0.34],
      resolution: 64,
      boneId: 'neck',
      ops: [
        blobOp([0, 0, 0], 0.5),
        // The visor has to protrude past the cranium, otherwise it is swallowed
        // by the head blob and the face reads as a blank egg.
        panelOp([0, -0.02, 0.52], { w: 0.74, h: 0.3, d: 0.26 }, 0.1),
        tubeOp([[-0.34, 0.3, -0.12], [-0.48, 0.52, -0.18], [-0.52, 0.66, -0.22]], 0.085),
        tubeOp([[0.34, 0.3, -0.12], [0.48, 0.52, -0.18], [0.52, 0.66, -0.22]], 0.085),
      ],
    });

    const buildArm = (side) => {
      const sign = side === 'L' ? -1 : 1;
      const arm = this.createNode({
        name: `Рука ${side}`,
        type: 'group',
        position: [sign * 0.31, 0.36, 0],
        boneId: `shoulder.${side}`,
      });
      const shoulder = this.createNode({
        name: `Плечо ${side}`,
        type: 'clay',
        parent: arm,
        position: [sign * 0.18, -0.06, 0],
        scale: [0.45, 0.45, 0.45],
        resolution: 56,
        ops: [
          // The upper arm reaches into the torso: separate floating parts read as
          // a broken blockout, so every limb overlaps its neighbour.
          tubeOp([[sign * -0.55, 0.06, 0], [0, 0.2, 0], [0, 0.28, 0]], 0.2),
          tubeOp([[0, 0.28, 0], [sign * 0.05, 0, 0], [sign * 0.02, -0.3, 0]], 0.2),
          blobOp([sign * 0.02, -0.28, 0], 0.24),
        ],
      });
      const claw = this.createNode({
        name: `Клешня ${side}`,
        type: 'zone',
        parent: arm,
        position: [sign * 0.2, -0.3, 0],
        scale: [0.26, 0.26, 0.26],
        resolution: 80,
        ops: [
          // Wrist link up into the shoulder, then a palm and two prongs with a
          // real gap between them — a pincer, not a rounded box.
          tubeOp([[0, 0.42, 0], [0, 0.18, 0], [0, 0.04, 0]], 0.15),
          panelOp([0, -0.02, 0], { w: 0.36, h: 0.18, d: 0.28 }, 0.13),
          tubeOp([[-0.22, 0.02, 0.04], [-0.26, -0.4, 0.05], [-0.2, -0.82, 0.02]], 0.12),
          tubeOp([[0.22, 0.02, -0.04], [0.26, -0.4, -0.05], [0.2, -0.82, -0.02]], 0.12),
        ],
        boneId: `wrist.${side}`,
      });
      return { arm, shoulder, claw };
    };

    const left = buildArm('L');
    const right = buildArm('R');

    // Two legs, not one column: a single support made the stance read as a
    // spinning top. Feet are panels so the silhouette gets a horizontal base.
    const leg = this.createNode({
      name: 'Опора',
      type: 'clay',
      position: [0, -0.54, 0],
      scale: [0.36, 0.36, 0.36],
      ops: [
        latheOp([-0.19, 0, 0], [{ y: -0.34, r: 0.1 }, { y: -0.08, r: 0.17 }, { y: 0.44, r: 0.14 }], 0.09),
        latheOp([0.19, 0, 0], [{ y: -0.34, r: 0.1 }, { y: -0.08, r: 0.17 }, { y: 0.44, r: 0.14 }], 0.09),
        panelOp([-0.19, -0.4, 0.06], { w: 0.3, h: 0.14, d: 0.46 }, 0.07),
        panelOp([0.19, -0.4, 0.06], { w: 0.3, h: 0.14, d: 0.46 }, 0.07),
      ],
    });

    // Start on the torso: it is the node the user most likely wants first, and
    // selecting a zone made the properties panel edit something never chosen.
    this.selectedNode = torso;
    this.activeNode = torso;
    return { torso, head, left, right, leg };
  }
}
