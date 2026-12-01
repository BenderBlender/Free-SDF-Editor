// Мех-гиббон №2 — первая фигура, собранная НОВОЙ концепцией.
//
// Робот 1–6 и gibbon01 собирались вручную из коробок: это булево выражение,
// а не существо. Здесь источник формы — граф суставов из POSE_LAB
// (`TEMPLATES.gibbon`), который превращается в стек через `buildCreatureOps`.
// Каждая деталь графа несёт `bone`; сверху лежат только механические надстройки.
//
// Что исправлено по вердикту критика (`research/gibbon-critic-01.md`):
//   * корпус — хребет капсулой вместо плиты на 0.95 м (был «стол»);
//   * пушка толстая, направлена вперёд, с барабаном и дулом;
//   * лента — звенья, а не нить;
//   * крюки с суставом, стопы с пальцами;
//   * ядро и глаз светятся (новая эмиссия пакета).
// Что осталось: автоскин по рёбрам и привязка лепки к кости — следующий шаг.
import * as THREE from 'three';
import { TEMPLATES, groundSpec } from '/src/creature.js';

const V = THREE.Vector3;
const BONE = '#cdd0cb';
const OX = '#6d2a24';
const DARK = '#2b2e33';
const STEEL = '#9aa0a6';
const HOT = '#ff7a1a';
const GOLD = '#ffc861';

const frameAt = (pos, rot = [0, 0, 0]) => {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rot[0] || 0, rot[1] || 0, rot[2] || 0, 'YXZ'));
  m.compose(new V(...pos), q, new V(1, 1, 1));
  return m;
};

export function build(d) {
  const n = d.nodeScene.selectedNode;
  const spec = groundSpec(TEMPLATES.gibbon.make());
  d.applyCreature(spec, 'Гиббон из графа суставов');
  const ops = n.ops;
  let seq = 0;

  const add = (group, name, bone, item) => {
    seq += 1;
    item.id = `g2-extra-${group}-${seq}`;
    item.group = group;
    item.name = name;
    if (bone) item.bone = bone;
    ops.push(item);
    return item;
  };
  const box = (pos, size, color, rot = [0, 0, 0], bevel = 0) => ({
    type: 'box', mode: 'union', sign: 1, hardness: 0.82, strengthFactor: 1.05, blend: 6,
    frame: frameAt(pos, rot), size: { w: size[0], h: size[1], d: size[2] }, radius: 0, bevel, color,
  });
  const disc = (pos, radius, height, color, rot = [0, 0, 0], glow = null) => ({
    type: 'disc', mode: 'union', sign: 1, hardness: 0.75, strengthFactor: 1.05, blend: 6,
    frame: frameAt(pos, rot), radius, height, bevel: 0.01, color, ...(glow ? { glow } : {}),
  });
  const seam = (pos, size, rot = [0, 0, 0]) => ({
    type: 'box', mode: 'subtract', sign: -1, hardness: 0.95, strengthFactor: 1.05, blend: 0,
    frame: frameAt(pos, rot), size: { w: size[0], h: size[1], d: size[2] }, radius: 0, bevel: 0,
  });
  const rod = (a, b, radius, color, profile = null) => ({
    type: 'tube', mode: 'union', sign: 1, hardness: 0.72, strengthFactor: 1.05, blend: 6,
    frame: new THREE.Matrix4(), points: [new V(...a), new V(...b)],
    radius: radius * 2, profile: profile || [{ t: 0, r: 1 }, { t: 1, r: 1 }],
    flatness: 1, ribs: null, pipe: null,
    ends: { a: { cap: 'flat' }, b: { cap: 'flat' } }, color,
  });
  const hook = (p0, p1, p2, p3, radius, color, bone) => ({
    ...rod(p0, p1, radius, color),
    points: [p0, p1, p2, p3].map((p) => new V(...p)),
    profile: [{ t: 0, r: 1 }, { t: 0.42, r: 0.85 }, { t: 0.78, r: 0.38 }, { t: 1, r: 0.08 }],
    bone,
  });

  // --- горб: три плиты с настоящими швами -------------------------------
  add('корпус', 'рюкзак · нижняя плита', 'chest', box([0, 1.03, -0.08], [0.34, 0.11, 0.52], BONE, [0.06, 0, 0], 0.01));
  add('корпус', 'рюкзак · верхняя плита', 'chest', box([0, 1.13, -0.12], [0.30, 0.09, 0.38], STEEL, [0.08, 0, 0], 0.01));
  add('корпус', 'рюкзак · шов', 'chest', seam([0, 1.09, -0.10], [0.40, 0.035, 0.60], [0.06, 0, 0]));
  add('корпус', 'щит слева', 'chest', box([-0.26, 0.92, -0.06], [0.05, 0.30, 0.46], BONE, [0, 0, -0.08], 0.01));
  add('корпус', 'щит справа', 'chest', box([0.26, 0.92, -0.06], [0.05, 0.30, 0.46], BONE, [0, 0, 0.08], 0.01));

  // --- пушка: ствол вперёд над плечом, барабан, дуло ----------------------
  add('пушка', 'станок', 'chest', box([0, 1.08, 0.16], [0.22, 0.18, 0.24], DARK));
  add('пушка', 'барабан', 'chest', disc([0, 1.10, 0.26], 0.105, 0.17, STEEL, [Math.PI / 2, 0, 0]));
  add('пушка', 'ствол', 'chest', rod([0, 1.10, 0.28], [0, 1.10, 0.92], 0.06, DARK));
  add('пушка', 'кожух', 'chest', box([0, 1.10, 0.50], [0.13, 0.13, 0.30], STEEL, [0, 0, 0], 0.012));
  add('пушка', 'дуло', 'chest', disc([0, 1.10, 0.94], 0.082, 0.10, STEEL, [Math.PI / 2, 0, 0]));
  // Лента — восемь отдельных звеньев по боковой дуге.
  for (let i = 0; i < 8; i += 1) {
    const t = i / 7;
    add('пушка', `звено ленты ${i + 1}`, 'chest',
      box([0.19 + 0.03 * Math.sin(t * Math.PI), 0.92 - t * 0.26, 0.22 - t * 0.18],
        [0.055, 0.045, 0.075], STEEL, [0.35, 0, 0], 0.008));
  }

  // --- грудь: ядро и светящийся зрачок ----------------------------------
  add('корпус', 'грудина', 'chest', box([0, 0.82, 0.62], [0.24, 0.20, 0.06], OX));
  add('корпус', 'ядро', 'chest', disc([0, 0.82, 0.665], 0.089, 0.05, HOT,
    [Math.PI / 2, 0, 0], { color: '#ff7a1a', size: 0.10, strength: 1 }));
  add('корпус', 'центр ядра', 'chest', disc([0, 0.82, 0.692], 0.040, 0.03, GOLD,
    [Math.PI / 2, 0, 0], { color: '#ffd07a', size: 0.055, strength: 1 }));

  // --- голова: визор с глазом, антенна короче ----------------------------
  add('голова', 'бровь', 'head', box([0, 0.885, 0.855], [0.22, 0.045, 0.10], DARK));
  add('голова', 'глаз', 'head', disc([0, 0.83, 0.872], 0.031, 0.035, HOT,
    [Math.PI / 2, 0, 0], { color: '#ff8a2a', size: 0.048, strength: 1 }));
  add('голова', 'челюсть', 'head', box([0, 0.74, 0.84], [0.16, 0.06, 0.12], OX));
  add('голова', 'антенна', 'head', rod([0.06, 0.86, 0.73], [0.11, 1.06, 0.64], 0.012, DARK));
  add('голова', 'набалдашник', 'head', disc([0.115, 1.065, 0.635], 0.021, 0.028, OX));

  // --- передние лапы: крюк с суставом ------------------------------------
  for (const sign of [-1, 1]) {
    const sfx = sign < 0 ? 'L' : 'R';
    const x = sign * 0.2295;
    add('рука', `плечевой диск ${sfx}`, `frontUpper${sfx}`,
      disc([sign * 0.26, 0.70, 0.44], 0.075, 0.13, DARK, [0, 0, Math.PI / 2]));
    add('рука', `локоть ${sfx}`, `frontLower${sfx}`,
      disc([x, 0.32, 0.41], 0.062, 0.11, DARK, [0, 0, Math.PI / 2]));
    add('рука', `кистевой шарнир ${sfx}`, `frontPaw${sfx}`,
      disc([x, -0.09, 0.52], 0.048, 0.09, DARK, [0, 0, Math.PI / 2]));
    add('рука', `крюк ${sfx}`, `frontPaw${sfx}`, hook(
      [x, -0.11, 0.54],
      [x, -0.25, 0.70],
      [x, -0.27, 0.86],
      [x, -0.14, 0.92],
      0.052, BONE, `frontPaw${sfx}`,
    ));
    add('рука', `шпорка ${sfx}`, `frontPaw${sfx}`, rod([x, -0.09, 0.50], [x, -0.20, 0.40], 0.024, DARK));
  }

  // --- задние лапы: цифтиградные пальцы ----------------------------------
  for (const sign of [-1, 1]) {
    const sfx = sign < 0 ? 'L' : 'R';
    const x = sign * 0.2295;
    for (let k = -1; k <= 1; k += 1) {
      add('нога', `палец ${sfx}${k + 2}`, `backPaw${sfx}`,
        box([x + k * 0.045, 0.012, -0.32], [0.038, 0.05, 0.15], k === 0 ? BONE : STEEL));
    }
    add('нога', `колено ${sfx}`, `backLower${sfx}`,
      disc([x, 0.40, -0.40], 0.065, 0.12, DARK, [0, 0, Math.PI / 2]));
  }

  n.rebuild(false);
  d.state.selectedOpId = null;
  d.setGizmoMode(null);
  d.camera.position.set(1.9, 0.68, 2.35);
  d.controls.target.set(0, 0.54, 0.05);
  d.controls.update();
  d.refreshProperties();

  const g = n.fields[0]?.geometry;
  const tris = g ? Math.round(Math.min(g.getAttribute('position').count, g.drawRange.count) / 3) : 0;
  return { ops: ops.length, tris, res: n.resolution, nodes: spec.nodes.length, bones: d.state.creatureBones.length };
}
