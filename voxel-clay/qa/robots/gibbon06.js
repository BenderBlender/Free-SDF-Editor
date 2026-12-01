// Мех-гиббон №6 — сборка по «библии референса» (research/GIBBON_REFERENCE_BIBLE.md).
//
// Что изменилось после gibbon05:
//  1. Палитра индустриальная: пыльно-серый корпус, чёрные шарниры, бордовые
//     шланги. Никаких бело-красных коробок.
//  2. Янтарная жалюзийная панель перенесена на наклонный СПИННОЙ ПЛАВНИК.
//     На кадрах 05.5 / 27.5 она стоит за головой, а не на лбу — gibbon05
//     светился глазом-точкой, и силуэт.reference терялся.
//  3. Корпус — слоистый блок с панелями, решётками, куполом и 6 портами;
//     граф остаётся внутренним скелетом, а не внешним видом.
//  4. Пушка вытянута до 1.1 L с дульным тормозом, казёнником и лентой из 16
//     звеньев. Голова — клин с круглым сенсором, подбородком и антенной.
//  5. Лапы: три крючка на каждой передней, цифтиградные трёхпалые задние.
//
// Масштаб: L = 0.72, всё укладывается в поле ±1.2 (дуло на z = 1.10).
import * as THREE from 'three';
import { TEMPLATES, POSE_PRESETS, groundSpec, scaleSpec } from '/src/creature.js';

const V = THREE.Vector3;
const GREY = '#59646b';      // верхние панели
const PALE = '#838d92';      // роторы и звенья ленты
const DARK = '#1e2326';      // шарниры, крюки, низ
const IRON = '#3a3f41';      // казённик, фартук
const RED = '#742f2a';       // шланги
const HOT = '#ff7a1a';
const GOLD = '#ffcf79';

const frameAt = (pos, rot = [0, 0, 0]) => {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rot[0] || 0, rot[1] || 0, rot[2] || 0, 'YXZ'));
  m.compose(new V(...pos), q, new V(1, 1, 1));
  return m;
};

const base = (group, name, bone) => ({
  id: '', group, name, bone, mode: 'union', sign: 1,
  hardness: 0.9, strengthFactor: 1.05, blend: 6,
});

const boxOp = (group, name, bone, pos, size, color, { rot = [0, 0, 0], bevel = 0.008, cut = false, glow = null } = {}) => ({
  ...base(group, name, bone),
  type: 'box',
  frame: frameAt(pos, rot),
  size: { w: size[0], h: size[1], d: size[2] },
  radius: 0, bevel, color,
  ...(cut ? { mode: 'subtract', sign: -1, hardness: 0.96, blend: 0 } : {}),
  ...(glow ? { glow } : {}),
});

const discOp = (group, name, bone, pos, radius, height, color, { rot = [0, 0, 0], bevel = 0.006, cut = false, glow = null } = {}) => ({
  ...base(group, name, bone),
  type: 'disc',
  frame: frameAt(pos, rot),
  radius, height, bevel, color,
  ...(cut ? { mode: 'subtract', sign: -1, hardness: 0.96, blend: 0 } : {}),
  ...(glow ? { glow } : {}),
});

const ballOp = (group, name, bone, pos, radius, color) => ({
  ...base(group, name, bone),
  type: 'blob', center: new V(...pos), radius, color,
});

const tubeOp = (group, name, bone, points, radius, color, { profile = null, ribs = null, cut = false } = {}) => ({
  ...base(group, name, bone),
  type: 'tube',
  frame: new THREE.Matrix4(),
  points: points.map((p) => new V(...p)),
  radius,
  profile: profile || [{ t: 0, r: 1 }, { t: 1, r: 1 }],
  flatness: 1,
  ribs,
  pipe: null,
  ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
  color,
  ...(cut ? { mode: 'subtract', sign: -1, hardness: 0.96, blend: 0 } : {}),
});

export function build(d) {
  const n = d.nodeScene.selectedNode;
  const spec = groundSpec(TEMPLATES.gibbon.make());
  // Хвоста у референса нет: длинный тонкий элемент позади — ствол пушки.
  spec.nodes = spec.nodes.filter((node) => !node.id.startsWith('tail'));
  scaleSpec(spec, 0.85);
  groundSpec(spec);
  const at = (id) => spec.nodes.find((node) => node.id === id);
  const move = (id, x, y, z) => {
    const node = at(id);
    if (node) node.p = [x, y, z];
  };
  // Прижатая поза: грудь выше таза, задние лапы под CORPUS, передние — вперёд.
  move('pelvis', 0, 0.60, -0.36);
  move('chest', 0, 0.66, 0.36);
  move('neck', 0, 0.70, 0.50);
  move('head', 0, 0.68, 0.65);
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    const x = s * 0.23;
    move(`frontHip${L}`, x, 0.58, 0.32);
    move(`frontUpper${L}`, s * 0.27, 0.36, 0.34);
    move(`frontLower${L}`, s * 0.29, 0.13, 0.40);
    move(`frontPaw${L}`, s * 0.29, 0.045, 0.46);
    move(`backHip${L}`, x, 0.56, -0.34);
    move(`backUpper${L}`, s * 0.25, 0.32, -0.40);
    move(`backLower${L}`, s * 0.25, 0.12, -0.28);
    move(`backPaw${L}`, s * 0.25, 0.045, -0.20);
  }
  for (const node of spec.nodes) {
    if (node.id === 'chest' || node.id === 'pelvis') node.color = GREY;
    else if (node.id.startsWith('back') || node.id.startsWith('frontUpper')) node.color = '#4b555b';
    else if (node.id === 'head' || node.id === 'neck') node.color = GREY;
    else node.color = DARK;
    if (node.r > 0.09) node.r *= 0.88; // скин — внутренний каркас, не весь объём
  }
  spec.pose = structuredClone(POSE_PRESETS.gibbon.pose);
  d.applyCreature(spec, 'Гиббон №6: каркас по biblioteka, 19 костей');
  const skin = d.applyCreatureSkin(spec);
  const ops = n.ops;
  let seq = 0;
  const add = (op) => {
    seq += 1;
    op.id = `g6-${seq}`;
    ops.push(op);
    return op;
  };

  // --- Корпус: слоистый горб с панелями и швами ---------------------------
  add(boxOp('корпус', 'корпус · нижний слой', 'chest', [0, 0.56, 0], [0.40, 0.16, 0.70], DARK));
  add(boxOp('корпус', 'корпус · средний слой', 'chest', [0, 0.64, -0.02], [0.36, 0.12, 0.66], GREY));
  add(boxOp('корпус', 'корпус · верхняя панель', 'chest', [0, 0.715, -0.02], [0.34, 0.045, 0.62], PALE, { bevel: 0.012 }));
  add(boxOp('корпус', 'шов слоёв', 'chest', [0, 0.665, -0.02], [0.38, 0.022, 0.67], DARK, { cut: true }));
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    add(boxOp('корпус', `боковой щит ${L}`, 'chest', [s * 0.195, 0.58, -0.06], [0.045, 0.16, 0.52], GREY, { rot: [0, 0, s * 0.07] }));
    add(boxOp('корпус', `воздухозаборник ${L}`, 'chest', [s * 0.22, 0.56, 0.22], [0.04, 0.10, 0.11], DARK));
  }
  // Верх: купол, две решётки, кластер из 6 портов, две антенны.
  add(discOp('горб', 'купол', 'chest', [0, 0.755, -0.05], 0.055, 0.055, GREY));
  for (const z of [0.14, -0.20]) {
    add(boxOp('горб', `решётка ${z}`, 'chest', [0, 0.742, z], [0.18, 0.012, 0.11], DARK));
    for (let i = 0; i < 5; i += 1) {
      add(boxOp('горб', `ребро ${z} · ${i}`, 'chest', [-0.07 + i * 0.035, 0.751, z], [0.008, 0.010, 0.10], PALE));
    }
  }
  for (let row = 0; row < 2; row += 1) {
    for (let col = 0; col < 3; col += 1) {
      add(discOp('горб', `порт ${row}${col}`, 'chest', [0.13, 0.742 + row * 0.002, -0.27 + col * 0.035], 0.012, 0.012, DARK, { rot: [0, 0, 0] }));
    }
  }
  add(tubeOp('горб', 'антенна L', 'chest', [[-0.11, 0.74, -0.24], [-0.16, 0.90, -0.34]], 0.007, DARK));
  add(tubeOp('горб', 'антенна R', 'chest', [[0.11, 0.74, -0.22], [0.15, 0.87, -0.31]], 0.007, DARK));

  // --- Наклонный плавник с янтарными жалюзи (главный светящийся элемент) ---
  const finRot = [-0.62, 0, 0];
  add(boxOp('горб', 'плавник · рама', 'chest', [0, 0.86, -0.31], [0.30, 0.30, 0.045], GREY, { rot: finRot, bevel: 0.014 }));
  add(boxOp('горб', 'плавник · жалюзи', 'chest', [0, 0.865, -0.275], [0.23, 0.22, 0.018], HOT,
    { rot: finRot, bevel: 0.006, glow: { color: '#ff7a1a', size: 0.34, strength: 1.35 } }));
  for (let i = 0; i < 5; i += 1) {
    const t = (i - 2) / 2;
    // Ребра жалюзи лежат в плоскости панели: шаг вдоль локальной оси Y рамы.
    add(boxOp('горб', `жалюзи · ламель ${i}`, 'chest',
      [0, 0.865 + t * 0.085, -0.275 + t * 0.055], [0.23, 0.012, 0.022], IRON, { rot: finRot }));
  }
  add(boxOp('горб', 'плавник · обшивка', 'chest', [0, 0.99, -0.39], [0.26, 0.16, 0.035], PALE, { rot: finRot, bevel: 0.01 }));

  // --- Голова-клин --------------------------------------------------------
  add(boxOp('голова', 'череп', 'head', [0, 0.685, 0.62], [0.22, 0.13, 0.25], GREY, { rot: [-0.16, 0, 0], bevel: 0.012 }));
  add(boxOp('голова', 'нос', 'head', [0, 0.655, 0.745], [0.14, 0.08, 0.09], PALE, { bevel: 0.008 }));
  add(discOp('голова', 'подбородок', 'head', [0, 0.575, 0.665], 0.052, 0.075, DARK, { rot: [Math.PI / 2, 0, 0] }));
  add(boxOp('голова', 'щиток', 'head', [0, 0.725, 0.70], [0.12, 0.025, 0.12], IRON, { rot: [-0.2, 0, 0] }));
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    add(discOp('голова', `сенсор ${L}`, 'head', [s * 0.118, 0.685, 0.625], 0.044, 0.022, DARK, { rot: [0, 0, Math.PI / 2] }));
    add(discOp('голова', `линза ${L}`, 'head', [s * 0.132, 0.685, 0.625], 0.020, 0.024, HOT,
      { rot: [0, 0, Math.PI / 2], glow: { color: '#ff8a2a', size: 0.08, strength: 0.75 } }));
    add(ballOp('голова', `подвес ${L}`, 'head', [s * 0.095, 0.56, 0.60], 0.028, DARK));
  }
  add(discOp('голова', 'купол головы', 'head', [0, 0.758, 0.60], 0.055, 0.045, GREY));
  for (let i = 0; i < 3; i += 1) {
    add(discOp('голова', `канистра ${i}`, 'head', [-0.06 + i * 0.06, 0.765, 0.52], 0.018, 0.055, PALE,
      { rot: [Math.PI / 2, 0, 0] }));
  }
  add(tubeOp('голова', 'антенна', 'head', [[0.08, 0.75, 0.56], [0.13, 0.92, 0.40]], 0.008, DARK));
  add(ballOp('голова', 'набалдашник', 'head', [0.13, 0.925, 0.40], 0.016, IRON));

  // --- Плечевые роторы: плоские диски с концентрическими кольцами ----------
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    const X = s * 0.235;
    add(discOp('ротор', `корпус ротора ${L}`, 'chest', [X, 0.60, 0.30], 0.115, 0.085, PALE,
      { rot: [0, 0, Math.PI / 2], bevel: 0.012 }));
    add(discOp('ротор', `кольцо ${L}`, 'chest', [s * 0.282, 0.60, 0.30], 0.078, 0.095, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(discOp('ротор', `ступица ${L}`, 'chest', [s * 0.295, 0.60, 0.30], 0.043, 0.105, GREY,
      { rot: [0, 0, Math.PI / 2], bevel: 0.008 }));
    for (let i = 0; i < 6; i += 1) {
      const a = (i / 6) * Math.PI * 2;
      add(ballOp('ротор', `болт ${L}${i}`, 'chest',
        [s * 0.29, 0.60 + Math.sin(a) * 0.09, 0.30 + Math.cos(a) * 0.09], 0.008, DARK));
    }
  }

  // --- Передние лапы: локоть, тонкое предплечье, три загнутых крючка -------
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    const X = s * 0.29;
    add(tubeOp('рука', `плечо ${L}`, `frontUpper${L}`,
      [[X, 0.56, 0.34], [X, 0.36, 0.36], [X, 0.16, 0.40]], 0.080, GREY,
      { profile: [{ t: 0, r: 1 }, { t: 0.5, r: 0.85 }, { t: 1, r: 0.62 }] }));
    add(discOp('рука', `локоть ${L}`, `frontUpper${L}`, [s * 0.315, 0.34, 0.37], 0.060, 0.05, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(tubeOp('рука', `предплечье ${L}`, `frontLower${L}`,
      [[X, 0.34, 0.37], [X, 0.19, 0.41], [X, 0.08, 0.45]], 0.052, '#4b555b',
      { profile: [{ t: 0, r: 1 }, { t: 1, r: 0.62 }] }));
    add(discOp('рука', `запястье ${L}`, `frontPaw${L}`, [X, 0.075, 0.45], 0.042, 0.045, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    for (let k = -1; k <= 1; k += 1) {
      const off = k * 0.036;
      const tip = 0.50 + (k === 0 ? 0.045 : 0);
      add(tubeOp('рука', `крюк ${L}${k}`, `frontPaw${L}`,
        [[X + off, 0.07, 0.45], [X + off, 0.025, 0.48], [X + off, 0.008, tip], [X + off, 0.035, tip + 0.035]],
        0.023, DARK,
        { profile: [{ t: 0, r: 1 }, { t: 0.6, r: 0.75 }, { t: 1, r: 0.22 }] }));
    }
  }

  // --- Задние лапы: цифтиградия, три тупых пальца --------------------------
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    const X = s * 0.25;
    add(tubeOp('нога', `бедро ${L}`, `backUpper${L}`,
      [[X, 0.55, -0.34], [X, 0.32, -0.40]], 0.072, GREY,
      { profile: [{ t: 0, r: 1 }, { t: 1, r: 0.9 }] }));
    add(discOp('нога', `колено ${L}`, `backUpper${L}`, [s * 0.29, 0.31, -0.40], 0.055, 0.05, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(tubeOp('нога', `голень ${L}`, `backLower${L}`,
      [[X, 0.31, -0.40], [X, 0.10, -0.25]], 0.046, '#4b555b',
      { profile: [{ t: 0, r: 1 }, { t: 1, r: 0.75 }] }));
    add(boxOp('нога', `стопа ${L}`, `backPaw${L}`, [X, 0.04, -0.19], [0.11, 0.05, 0.15], IRON, { bevel: 0.01 }));
    for (let k = -1; k <= 1; k += 1) {
      add(ballOp('нога', `палец ${L}${k}`, `backPaw${L}`,
        [X + k * 0.033, 0.035, -0.10 - Math.abs(k) * 0.012], 0.022, DARK));
    }
  }

  // --- Пушка: казённик, длинный ствол, дульный тормоз, лента ---------------
  add(discOp('пушка', 'казённик', 'chest', [0.16, 0.58, 0.26], 0.062, 0.18, PALE,
    { rot: [Math.PI / 2, 0, 0], bevel: 0.01 }));
  add(boxOp('пушка', 'станок', 'chest', [0.16, 0.58, 0.30], [0.11, 0.10, 0.20], IRON, { bevel: 0.01 }));
  add(tubeOp('пушка', 'ствол', 'chest', [[0.16, 0.58, 0.36], [0.16, 0.58, 1.06]], 0.026, DARK));
  add(discOp('пушка', 'кольцо ствола', 'chest', [0.16, 0.58, 0.52], 0.034, 0.045, PALE,
    { rot: [Math.PI / 2, 0, 0] }));
  add(discOp('пушка', 'дульный тормоз', 'chest', [0.16, 0.58, 1.065], 0.039, 0.075, IRON,
    { rot: [Math.PI / 2, 0, 0], bevel: 0.006 }));
  for (const s of [-1, 1]) {
    add(boxOp('пушка', `прорезь дула ${s}`, 'chest', [0.16 + s * 0.038, 0.58, 1.07], [0.012, 0.045, 0.05], DARK,
      { cut: true }));
  }
  add(tubeOp('пушка', 'подача', 'chest', [[0.16, 0.49, 0.28], [0.16, 0.34, 0.16]], 0.030, IRON,
    { ribs: { count: 9, depth: 0.45 } }));
  // Патронная лента — дуга из 16 звеньев под казёнником.
  for (let i = 0; i < 16; i += 1) {
    const t = i / 15;
    const z = 0.28 - 0.40 * t;
    const y = 0.40 - 0.19 * Math.sin(Math.PI * t);
    add(boxOp('лента', `звено ${i}`, 'chest', [0.16, y, z], [0.035, 0.026, 0.034],
      i % 2 ? PALE : IRON, { bevel: 0.004 }));
    if (i % 2 === 0) {
      add(ballOp('лента', `гильза ${i}`, 'chest', [0.16, y + 0.018, z], 0.014, GREY));
    }
  }

  // --- Брюшная пластина, заклёпки, красные шланги --------------------------
  add(boxOp('брюхо', 'фартук', 'chest', [0, 0.30, -0.06], [0.30, 0.18, 0.44], IRON,
    { bevel: 0.018 }));
  add(boxOp('брюхо', 'рельеф фартука', 'chest', [0, 0.30, 0.165], [0.12, 0.12, 0.012], DARK));
  for (let row = 0; row < 5; row += 1) {
    for (let col = 0; col < 6; col += 1) {
      const x = -0.12 + col * 0.048;
      const y = 0.235 + row * 0.032;
      add(ballOp('брюхо', `заклёпка ${row}${col}`, 'chest', [x, y, 0.176], 0.010, PALE));
    }
  }
  for (const s of [-1, 1]) {
    add(tubeOp('брюхо', `подкос ${s}`, 'chest',
      [[s * 0.12, 0.54, -0.15], [s * 0.12, 0.38, -0.13]], 0.012, DARK));
    add(tubeOp('брюхо', `шланга ${s}`, 'chest',
      [[s * 0.10, 0.34, -0.02], [s * 0.13, 0.46, 0.16], [s * 0.09, 0.58, 0.38]], 0.018, RED));
  }
  add(discOp('брюхо', 'ядро', 'chest', [0, 0.42, 0.28], 0.038, 0.030, HOT,
    { rot: [Math.PI / 2, 0, 0], glow: { color: '#ff7a1a', size: 0.10, strength: 0.7 } }));

  n.rebuild(false);
  d.state.selectedOpId = null;
  d.setGizmoMode(null);
  d.refreshProperties();
  const g = n.fields[0]?.geometry;
  const tris = g ? Math.round(Math.min(g.getAttribute('position').count, g.drawRange.count) / 3) : 0;
  return {
    ops: ops.length, tris, skinTris: skin?.triangles ?? 0, res: n.resolution,
    nodes: spec.nodes.length, bones: skin?.bones.length ?? 0,
    note: 'по biblioteka: плавник, клин-голова, пушка, лента, фартук',
  };
}
