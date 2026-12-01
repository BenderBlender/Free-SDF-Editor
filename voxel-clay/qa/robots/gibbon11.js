// Мех-гиббон №11 — четвёртый цикл: скин больше не закрывает панели.
//
// Крупный план gibbon10 показал настоящую причину «пустого верха»: автоскин
// груди (r=0.09 при y=0.38) поднимался до y≈0.47, а декоративные панели и
// решётки лежали на 0.44–0.45 — то есть были внутри скина. Здесь скин
// облегчён (r=0.065), а верхняя поверхность поднята на 0.46–0.50.
// Дополнительно: фартук получил заклёпки на НИЖНЕЙ грани (face:'y', negative),
// потому что вид снизу показывал гладкую плиту.
//
// Источники: research/GIBBON_REFERENCE_BIBLE.md, research/gibbon-critic-06.md.
import * as THREE from 'three';
import { TEMPLATES, POSE_PRESETS, groundSpec, scaleSpec } from '/src/creature.js';

const V = THREE.Vector3;
const GREY = '#59646b';
const PALE = '#838d92';
const DARK = '#1e2326';
const IRON = '#3a3f41';
const RED = '#8a3a32';
const HOT = '#ff7a1a';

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
  ...base(group, name, bone), type: 'box', frame: frameAt(pos, rot),
  size: { w: size[0], h: size[1], d: size[2] }, radius: 0, bevel, color,
  ...(cut ? { mode: 'subtract', sign: -1, hardness: 0.96, blend: 0 } : {}),
  ...(glow ? { glow } : {}),
});
// Решётка — та же коробка, но с прорезями в ядре. Один оператор вместо
// набора невидимых брусков; ширина 0.024 = 1.5 ячейки на 128³, а с учётом
// мягкой фаски проёма читается как вентиляция (VENT_OK в check-vent-node).
const ventOp = (group, name, bone, pos, size, color, slots, extra = {}) => ({
  ...boxOp(group, name, bone, pos, size, color, extra),
  slots,
});
const discOp = (group, name, bone, pos, radius, height, color, { rot = [0, 0, 0], bevel = 0.005, cut = false, glow = null } = {}) => ({
  ...base(group, name, bone), type: 'disc', frame: frameAt(pos, rot), radius, height, bevel, color,
  ...(cut ? { mode: 'subtract', sign: -1, hardness: 0.96, blend: 0 } : {}),
  ...(glow ? { glow } : {}),
});
const ballOp = (group, name, bone, pos, radius, color) => ({
  ...base(group, name, bone), type: 'blob', center: new V(...pos), radius, color,
});
const tubeOp = (group, name, bone, points, radius, color, { profile = null, ribs = null, cut = false } = {}) => ({
  ...base(group, name, bone), type: 'tube', frame: new THREE.Matrix4(),
  points: points.map((p) => new V(...p)), radius,
  profile: profile || [{ t: 0, r: 1 }, { t: 1, r: 1 }],
  flatness: 1, ribs, pipe: null,
  ends: { a: { cap: 'flat' }, b: { cap: 'flat' } }, color,
  ...(cut ? { mode: 'subtract', sign: -1, hardness: 0.96, blend: 0 } : {}),
});

export function build(d) {
  const n = d.nodeScene.selectedNode;
  const spec = groundSpec(TEMPLATES.gibbon.make());
  spec.nodes = spec.nodes.filter((node) => !node.id.startsWith('tail'));
  scaleSpec(spec, 0.72);
  groundSpec(spec);
  const move = (id, p) => {
    const node = spec.nodes.find((x) => x.id === id);
    if (node) node.p = p;
  };
  move('pelvis', [0, 0.34, -0.32]);
  move('chest', [0, 0.38, 0.32]);
  move('neck', [0, 0.40, 0.48]);
  move('head', [0, 0.39, 0.60]);
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    move(`frontHip${L}`, [s * 0.14, 0.37, 0.30]);
    move(`frontUpper${L}`, [s * 0.16, 0.23, 0.44]);
    move(`frontLower${L}`, [s * 0.16, 0.10, 0.62]);
    move(`frontPaw${L}`, [s * 0.16, 0.045, 0.72]);
    move(`backHip${L}`, [s * 0.12, 0.33, -0.30]);
    move(`backUpper${L}`, [s * 0.14, 0.18, -0.38]);
    move(`backLower${L}`, [s * 0.14, 0.09, -0.24]);
    move(`backPaw${L}`, [s * 0.14, 0.045, -0.17]);
  }
  for (const node of spec.nodes) {
    if (node.id === 'chest' || node.id === 'pelvis') { node.color = GREY; node.r = 0.065; }
    else if (node.id === 'neck' || node.id === 'head') { node.color = GREY; node.r = 0.055; }
    else if (node.id.startsWith('front')) { node.color = '#4b555b'; node.r = 0.048; }
    else { node.color = DARK; node.r = 0.045; }
  }
  spec.pose = structuredClone(POSE_PRESETS.gibbon.pose);
  d.applyCreature(spec, 'Гиббон №7: низкий корпус, длинные передние лапы');
  const skin = d.applyCreatureSkin(spec);
  const ops = n.ops;
  let seq = 0;
  const add = (op) => { seq += 1; op.id = `g7-${seq}`; ops.push(op); return op; };

  // --- Компактный слоистый корпус ----------------------------------------
  add(boxOp('корпус', 'низ', 'chest', [0, 0.32, 0], [0.26, 0.075, 0.66], DARK));
  add(boxOp('корпус', 'середина', 'chest', [0, 0.375, -0.01], [0.25, 0.07, 0.62], GREY));
  // Верх поднят над автоскином: в gibbon10 панели лежали на y 0.44, а скин
  // груди (r=0.09 при y=0.38) доходил до 0.47 и просто закрывал их. Скин
  // облегчён до r=0.065, а декоративная поверхность перенесена на 0.46+.
  add(boxOp('корпус', 'верхняя панель', 'chest', [0, 0.46, -0.01], [0.24, 0.032, 0.58], PALE, { bevel: 0.008 }));
  add(boxOp('корпус', 'шов слоёв', 'chest', [0, 0.374, -0.01], [0.27, 0.04, 0.63], DARK, { cut: true }));
  for (const z of [0.16, -0.18]) {
    add(boxOp('корпус', `шов панели ${z}`, 'chest', [0, 0.472, z], [0.25, 0.035, 0.04], DARK, { cut: true }));
  }
  for (const [z, w] of [[0.04, 0.09], [-0.27, 0.07]]) {
    add(boxOp('корпус', `лючок ${z}`, 'chest', [-0.06, 0.48, z], [w, 0.010, 0.07], IRON));
  }
  for (const s of [-1, 1]) {
    add(boxOp('корпус', `боковой щит ${s}`, 'chest', [s * 0.135, 0.35, -0.05], [0.03, 0.09, 0.46], GREY));
    add(ventOp('корпус', `заборник ${s}`, 'chest', [s * 0.152, 0.35, 0.20], [0.025, 0.075, 0.14], IRON,
      { axis: 'z', count: 3, width: 0.024, depth: 0.7 }));
  }

  // --- Верх горба: купол, 2 решётки, 6 портов, 2 антенны -------------------
  add(discOp('горб', 'купол', 'chest', [0, 0.49, -0.05], 0.045, 0.038, GREY));
  // Два банка разной величины: крупный сзади, малый спереди. Подложка
  // #1e2326 даёт контраст, глубина 0.40 — утопление, а не сквозная дыра.
  add(ventOp('горб', 'решётка · задняя', 'chest', [0, 0.488, -0.20], [0.16, 0.018, 0.09], PALE,
    { axis: 'x', count: 3, width: 0.026, depth: 0.40, backing: '#1e2326' }));
  add(ventOp('горб', 'решётка · передняя', 'chest', [0, 0.488, 0.09], [0.11, 0.018, 0.06], PALE,
    { axis: 'x', count: 2, width: 0.026, depth: 0.40, backing: '#1e2326' }));
  // Кластер 2×3 в правом заднем квадранте: светлая оправа + тёмный зрачок.
  for (let row = 0; row < 2; row += 1) {
    for (let col = 0; col < 3; col += 1) {
      const p = [0.075 + row * 0.04, -0.29 + col * 0.028];
      add(discOp('горб', `оправа ${row}${col}`, 'chest', [p[0], 0.488, p[1]], 0.026, 0.012, PALE));
      add(discOp('горб', `порт ${row}${col}`, 'chest', [p[0], 0.496, p[1]], 0.018, 0.016, DARK));
    }
  }
  for (const [id, base, tip] of [
    ['L', [-0.08, 0.49, -0.24], [-0.13, 0.64, -0.36]],
    ['R', [0.08, 0.49, -0.20], [0.12, 0.62, -0.32]],
  ]) {
    add(discOp('горб', `основание антенны ${id}`, 'chest', base, 0.024, 0.030, IRON));
    add(tubeOp('горб', `антенна ${id}`, 'chest', [base, tip], 0.014, DARK));
  }

  // --- Наклонный плавник: 35°, высота 0.22 над корпусом -------------------
  const finRot = [-0.61, 0, 0];
  add(boxOp('горб', 'плавник · рама', 'chest', [0, 0.49, -0.30], [0.21, 0.20, 0.035], GREY,
    { rot: finRot, bevel: 0.010 }));
  add(boxOp('горб', 'плавник · жалюзи', 'chest', [0, 0.495, -0.272], [0.16, 0.155, 0.014], HOT,
    { rot: finRot, bevel: 0.004, glow: { color: '#ff7a1a', size: 0.23, strength: 0.75 } }));
  for (let i = 0; i < 5; i += 1) {
    const t = (i - 2) / 2;
    // Поворот X = −0.61: локальная ось Y даёт в мире (0, +0.82·t, −0.57·t);
    // нормаль панели — (0, +0.57, +0.82). Смещаем ламель вперёд по нормали.
    add(boxOp('горб', `ламель ${i}`, 'chest',
      [0, 0.495 + t * 0.060 + 0.006, -0.272 - t * 0.042 + 0.008],
      [0.16, 0.011, 0.018], IRON, { rot: finRot }));
  }
  add(boxOp('горб', 'плавник · обшивка', 'chest', [0, 0.565, -0.36], [0.19, 0.10, 0.025], PALE,
    { rot: finRot, bevel: 0.006 }));

  // --- Голова-клин --------------------------------------------------------
  add(boxOp('голова', 'череп', 'head', [0, 0.395, 0.59], [0.17, 0.10, 0.21], GREY,
    { rot: [-0.16, 0, 0], bevel: 0.010 }));
  add(boxOp('голова', 'нос', 'head', [0, 0.375, 0.705], [0.11, 0.065, 0.075], PALE));
  add(discOp('голова', 'подбородок', 'head', [0, 0.325, 0.635], 0.045, 0.06, DARK, { rot: [Math.PI / 2, 0, 0] }));
  add(boxOp('голова', 'щиток', 'head', [0, 0.435, 0.665], [0.10, 0.020, 0.10], IRON, { rot: [-0.2, 0, 0] }));
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    add(discOp('голова', `оправа ${L}`, 'head', [s * 0.092, 0.40, 0.60], 0.038, 0.02, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(discOp('голова', `линза ${L}`, 'head', [s * 0.104, 0.40, 0.60], 0.017, 0.022, HOT,
      { rot: [0, 0, Math.PI / 2], glow: { color: '#ff8a2a', size: 0.07, strength: 0.7 } }));
    add(ballOp('голова', `подвес ${L}`, 'head', [s * 0.07, 0.31, 0.56], 0.024, DARK));
  }
  add(discOp('голова', 'купол', 'head', [0, 0.455, 0.57], 0.042, 0.035, GREY));
  for (let i = 0; i < 3; i += 1) {
    add(discOp('голова', `канистра ${i}`, 'head', [-0.04 + i * 0.04, 0.465, 0.50], 0.014, 0.04, PALE,
      { rot: [Math.PI / 2, 0, 0] }));
  }
  add(tubeOp('голова', 'антенна', 'head', [[0.06, 0.45, 0.55], [0.10, 0.60, 0.42]], 0.007, DARK));
  add(ballOp('голова', 'набалдашник', 'head', [0.10, 0.605, 0.42], 0.014, IRON));

  // --- Плечевые роторы ----------------------------------------------------
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    add(discOp('ротор', `корпус ${L}`, 'chest', [s * 0.16, 0.36, 0.26], 0.085, 0.065, PALE,
      { rot: [0, 0, Math.PI / 2], bevel: 0.008 }));
    add(discOp('ротор', `кольцо ${L}`, 'chest', [s * 0.198, 0.36, 0.26], 0.060, 0.075, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(discOp('ротор', `ступица ${L}`, 'chest', [s * 0.207, 0.36, 0.26], 0.033, 0.085, GREY,
      { rot: [0, 0, Math.PI / 2] }));
    for (let i = 0; i < 5; i += 1) {
      const a = (i / 5) * Math.PI * 2;
      add(ballOp('ротор', `болт ${L}${i}`, 'chest',
        [s * 0.203, 0.36 + Math.sin(a) * 0.068, 0.26 + Math.cos(a) * 0.068], 0.008, DARK));
    }
  }

  // --- Передние лапы: длинные, с локтем и тремя крючками -------------------
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    const X = s * 0.16;
    add(tubeOp('рука', `плечо ${L}`, `frontUpper${L}`,
      [[X, 0.37, 0.30], [X, 0.24, 0.44], [X, 0.14, 0.57]], 0.062, GREY,
      { profile: [{ t: 0, r: 1 }, { t: 0.5, r: 0.84 }, { t: 1, r: 0.64 }] }));
    add(discOp('рука', `локоть ${L}`, `frontUpper${L}`, [s * 0.18, 0.23, 0.45], 0.048, 0.05, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(tubeOp('рука', `предплечье ${L}`, `frontLower${L}`,
      [[X, 0.23, 0.45], [X, 0.12, 0.60], [X, 0.06, 0.70]], 0.044, '#4b555b',
      { profile: [{ t: 0, r: 1 }, { t: 1, r: 0.66 }] }));
    add(discOp('рука', `запястье ${L}`, `frontPaw${L}`, [X, 0.065, 0.70], 0.036, 0.04, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    for (let k = -1; k <= 1; k += 1) {
      const off = k * 0.032;
      const tip = 0.77 + (k === 0 ? 0.035 : 0);
      add(tubeOp('рука', `крюк ${L}${k}`, `frontPaw${L}`,
        [[X + off, 0.065, 0.70], [X + off, 0.025, 0.745], [X + off, 0.006, tip], [X + off, 0.030, tip + 0.03]],
        0.029, DARK,
        { profile: [{ t: 0, r: 1 }, { t: 0.6, r: 0.72 }, { t: 1, r: 0.22 }] }));
    }
  }

  // --- Задние лапы: короткие, под корпусом, цифтиградные ------------------
  for (const s of [-1, 1]) {
    const L = s < 0 ? 'L' : 'R';
    const X = s * 0.14;
    add(tubeOp('нога', `бедро ${L}`, `backUpper${L}`,
      [[X, 0.33, -0.30], [X, 0.18, -0.38]], 0.055, GREY));
    add(discOp('нога', `колено ${L}`, `backUpper${L}`, [s * 0.16, 0.17, -0.38], 0.045, 0.045, DARK,
      { rot: [0, 0, Math.PI / 2] }));
    add(tubeOp('нога', `голень ${L}`, `backLower${L}`,
      [[X, 0.17, -0.38], [X, 0.07, -0.23]], 0.038, '#4b555b'));
    add(boxOp('нога', `стопа ${L}`, `backPaw${L}`, [X, 0.032, -0.17], [0.09, 0.04, 0.12], IRON));
    for (let k = -1; k <= 1; k += 1) {
      add(ballOp('нога', `палец ${L}${k}`, `backPaw${L}`,
        [X + k * 0.028, 0.03, -0.10 - Math.abs(k) * 0.01], 0.020, DARK));
    }
  }

  // --- Пушка, дульный тормоз, лента --------------------------------------
  add(discOp('пушка', 'казённик', 'chest', [0.10, 0.36, 0.26], 0.052, 0.14, PALE,
    { rot: [Math.PI / 2, 0, 0], bevel: 0.007 }));
  add(boxOp('пушка', 'станок', 'chest', [0.10, 0.36, 0.29], [0.09, 0.08, 0.16], IRON));
  add(tubeOp('пушка', 'ствол', 'chest', [[0.10, 0.36, 0.35], [0.10, 0.36, 1.06]], 0.022, DARK));
  add(discOp('пушка', 'кольцо ствола', 'chest', [0.10, 0.36, 0.51], 0.029, 0.040, PALE,
    { rot: [Math.PI / 2, 0, 0] }));
  add(discOp('пушка', 'дульный тормоз', 'chest', [0.10, 0.36, 1.065], 0.033, 0.065, IRON,
    { rot: [Math.PI / 2, 0, 0] }));
  for (const s of [-1, 1]) {
    add(boxOp('пушка', `прорезь ${s}`, 'chest', [0.10 + s * 0.032, 0.36, 1.07], [0.012, 0.038, 0.045], DARK,
      { cut: true }));
  }
  add(tubeOp('пушка', 'подача', 'chest', [[0.10, 0.29, 0.28], [0.10, 0.19, 0.14]], 0.026, IRON,
    { ribs: { count: 9, depth: 0.5 } }));
  for (let i = 0; i < 16; i += 1) {
    const t = i / 15;
    const z = 0.30 - 0.42 * t;
    const y = 0.29 - 0.16 * Math.sin(Math.PI * t);
    add(boxOp('лента', `звено ${i}`, 'chest', [0.13, y, z], [0.038, 0.030, 0.040],
      i % 2 ? PALE : IRON));
    if (i % 2 === 0) add(ballOp('лента', `гильза ${i}`, 'chest', [0.13, y + 0.020, z], 0.016, GREY));
  }

  // --- Фартук с заклёпками, шланги ---------------------------------------
  const apron = add(boxOp('брюхо', 'фартук', 'chest', [0, 0.19, -0.05], [0.22, 0.13, 0.34], IRON,
    { bevel: 0.012 }));
  // Ряд полусфер считается в ядре плиты: 30 отдельных шариков ушли из стека.
  apron.studs = { face: 'z', rows: 5, cols: 5, radius: 0.018, color: PALE };
  // Нижняя грань тоже заклёпана: на кадре bottom критик видел гладкую плиту.
  const underside = add(boxOp('брюхо', 'фартук · низ', 'chest', [0, 0.118, -0.05], [0.22, 0.022, 0.34], IRON,
    { bevel: 0.004 }));
  underside.studs = { face: 'y', negative: true, rows: 5, cols: 6, radius: 0.012, color: PALE };
  add(boxOp('брюхо', 'рельеф', 'chest', [0, 0.19, 0.128], [0.10, 0.09, 0.012], DARK));
  for (const s of [-1, 1]) {
    add(tubeOp('брюхо', `подкос ${s}`, 'chest',
      [[s * 0.09, 0.31, -0.16], [s * 0.09, 0.24, -0.13]], 0.011, DARK));
    add(tubeOp('брюхо', `шланга ${s}`, 'chest',
      [[s * 0.09, 0.20, -0.02], [s * 0.11, 0.29, 0.18], [s * 0.08, 0.38, 0.42]], 0.024, RED));
  }
  add(discOp('брюхо', 'ядро', 'chest', [0, 0.30, 0.26], 0.032, 0.026, HOT,
    { rot: [Math.PI / 2, 0, 0], glow: { color: '#ff7a1a', size: 0.09, strength: 0.6 } }));

  n.rebuild(false);
  d.state.selectedOpId = null;
  d.setGizmoMode(null);
  d.refreshProperties();
  const g = n.fields[0]?.geometry;
  const tris = g ? Math.round(Math.min(g.getAttribute('position').count, g.drawRange.count) / 3) : 0;
  return {
    ops: ops.length, tris, skinTris: skin?.triangles ?? 0, res: n.resolution,
    nodes: spec.nodes.length, bones: skin?.bones.length ?? 0,
    note: 'перекомпоновка по критику №4: высота ~0.61, ширина ~0.42',
  };
}
