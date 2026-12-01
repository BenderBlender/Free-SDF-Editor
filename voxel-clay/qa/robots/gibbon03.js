// Мех-гиббон №3 — первая фигура с АВТОСКИНОМ из POSE_LAB.
//
// Отличие от gibbon02: тело — одна замкнутая оболочка, снятая с графа суставов
// (35 048 треугольников, 19 костей, 0 открытых рёбер), а в поле остались только
// механические надстройки. Критик №2 отказал именно за разрозненность звеньев;
// здесь кости несуществуют отдельными предметами — они слиты в тело.
//
// Проверка по четырём кадрам: голова читается под стволом, плечи выше головы,
// крюки и пальцы прилипают к скину, ядро и глаз светятся.
import * as THREE from 'three';
import { TEMPLATES, groundSpec } from '/src/creature.js';

const V = THREE.Vector3;
const BONE = '#d2d5cf';
const OX = '#6d2a24';
const DARK = '#2b2e33';
const STEEL = '#9aa0a6';
const HOT = '#ff7a1a';
const GOLD = '#ffcf79';

const frameAt = (pos, rot = [0, 0, 0]) => {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rot[0] || 0, rot[1] || 0, rot[2] || 0, 'YXZ'));
  m.compose(new V(...pos), q, new V(1, 1, 1));
  return m;
};

export function build(d) {
  const n = d.nodeScene.selectedNode;
  const spec = groundSpec(TEMPLATES.gibbon.make());
  d.applyCreature(spec, 'Гиббон: граф суставов');
  const skin = d.applyCreatureSkin(spec);
  const ops = n.ops;
  let seq = 0;

  const add = (group, name, bone, item) => {
    seq += 1;
    item.id = `g3-${group}-${seq}`;
    item.group = group;
    item.name = name;
    if (bone) item.bone = bone;
    ops.push(item);
  };
  const box = (pos, size, color, rot = [0, 0, 0], bevel = 0.01) => ({
    type: 'box', mode: 'union', sign: 1, hardness: 0.82, strengthFactor: 1.05, blend: 8,
    frame: frameAt(pos, rot), size: { w: size[0], h: size[1], d: size[2] }, radius: 0, bevel, color,
  });
  const disc = (pos, radius, height, color, rot = [0, 0, 0], glow = null) => ({
    type: 'disc', mode: 'union', sign: 1, hardness: 0.75, strengthFactor: 1.05, blend: 8,
    frame: frameAt(pos, rot), radius, height, bevel: 0.012, color, ...(glow ? { glow } : {}),
  });
  const rod = (a, b, radius, color) => ({
    type: 'tube', mode: 'union', sign: 1, hardness: 0.72, strengthFactor: 1.05, blend: 8,
    frame: new THREE.Matrix4(), points: [new V(...a), new V(...b)], radius: radius * 2,
    profile: [{ t: 0, r: 1 }, { t: 1, r: 1 }], flatness: 1, ribs: null, pipe: null,
    ends: { a: { cap: 'flat' }, b: { cap: 'flat' } }, color,
  });
  const hook = (pts, radius, color, bone) => ({
    ...rod(pts[0], pts[1], radius, color),
    points: pts.map((p) => new V(...p)),
    profile: [{ t: 0, r: 1 }, { t: 0.4, r: 0.9 }, { t: 0.78, r: 0.4 }, { t: 1, r: 0.09 }],
    bone,
  });

  // Горб — над скином, но не заменяет его: три плиты и настоящий шов.
  add('корпус', 'рюкзак · низ', 'chest', box([0, 0.98, -0.12], [0.40, 0.11, 0.58], BONE));
  add('корпус', 'рюкзак · верх', 'chest', box([0, 1.08, -0.16], [0.34, 0.09, 0.42], STEEL));
  add('корпус', 'рюкзак · шов', 'chest', {
    ...box([0, 1.04, -0.14], [0.46, 0.035, 0.64], DARK),
    mode: 'subtract', sign: -1, hardness: 0.95, blend: 0,
  });
  for (const s of [-1, 1]) {
    add('корпус', `щит ${s < 0 ? 'L' : 'R'}`, 'chest',
      box([s * 0.27, 0.85, -0.08], [0.05, 0.32, 0.48], BONE, [0, 0, s * 0.08]));
  }

  // Пушка: ствол над головой, барабан сзади, дуло впереди.
  add('пушка', 'станок', 'chest', box([0, 1.04, 0.18], [0.24, 0.18, 0.24], DARK));
  add('пушка', 'барабан', 'chest', disc([0, 1.07, 0.28], 0.11, 0.17, STEEL, [Math.PI / 2, 0, 0]));
  add('пушка', 'ствол', 'chest', rod([0, 1.07, 0.30], [0, 1.07, 0.88], 0.062, DARK));
  add('пушка', 'кожух', 'chest', box([0, 1.07, 0.52], [0.14, 0.14, 0.30], STEEL));
  add('пушка', 'дуло', 'chest', disc([0, 1.07, 0.90], 0.085, 0.10, STEEL, [Math.PI / 2, 0, 0]));
  for (let i = 0; i < 8; i += 1) {
    const t = i / 7;
    add('пушка', `звено ленты ${i + 1}`, 'chest',
      box([0.21 + 0.025 * Math.sin(t * Math.PI), 0.88 - t * 0.28, 0.26 - t * 0.20],
        [0.055, 0.045, 0.075], STEEL, [0.35, 0, 0]));
  }

  // Грудь: бордовая пластина, оранжевое ядро и горячий центр.
  add('корпус', 'грудина', 'chest', box([0, 0.70, 0.66], [0.26, 0.22, 0.06], OX));
  add('корпус', 'ядро', 'chest', disc([0, 0.70, 0.705], 0.095, 0.05, HOT,
    [Math.PI / 2, 0, 0], { color: '#ff7a1a', size: 0.13, strength: 1 }));
  add('корпус', 'центр ядра', 'chest', disc([0, 0.70, 0.732], 0.045, 0.03, GOLD,
    [Math.PI / 2, 0, 0], { color: '#ffd07a', size: 0.07, strength: 1 }));

  // Голова вынесена вперёд и вниз относительно ствола: она читается отдельно.
  add('голова', 'бровь', 'head', box([0, 0.79, 0.885], [0.23, 0.045, 0.09], DARK));
  add('голова', 'глаз', 'head', disc([0, 0.735, 0.902], 0.034, 0.035, HOT,
    [Math.PI / 2, 0, 0], { color: '#ff8a2a', size: 0.06, strength: 1 }));
  add('голова', 'челюсть', 'head', box([0, 0.65, 0.87], [0.17, 0.06, 0.12], OX));
  add('голова', 'антенна', 'head', rod([0.07, 0.78, 0.75], [0.13, 0.98, 0.66], 0.013, DARK));
  add('голова', 'набалдашник', 'head', disc([0.135, 0.985, 0.655], 0.022, 0.03, OX));

  // Передние лапы: крюк растёт из самого скина, а не из висящего шарнира.
  for (const sign of [-1, 1]) {
    const sfx = sign < 0 ? 'L' : 'R';
    const x = sign * 0.27;
    add('рука', `локоть ${sfx}`, `frontLower${sfx}`,
      disc([x, 0.29, 0.42], 0.058, 0.10, DARK, [0, 0, Math.PI / 2]));
    add('рука', `кистевой шарнир ${sfx}`, `frontPaw${sfx}`,
      disc([x, -0.08, 0.48], 0.05, 0.09, DARK, [0, 0, Math.PI / 2]));
    add('рука', `крюк ${sfx}`, `frontPaw${sfx}`, hook([
      [x, -0.10, 0.50], [x, -0.25, 0.67], [x, -0.27, 0.84], [x, -0.14, 0.91],
    ], 0.054, BONE, `frontPaw${sfx}`));
    add('рука', `шпорка ${sfx}`, `frontPaw${sfx}`, rod([x, -0.09, 0.46], [x, -0.20, 0.37], 0.024, DARK));
  }

  // Задние лапы: пальцы сидят на стопе, сустав — на голени.
  for (const sign of [-1, 1]) {
    const sfx = sign < 0 ? 'L' : 'R';
    const x = sign * 0.27;
    add('нога', `колено ${sfx}`, `backLower${sfx}`,
      disc([x, 0.36, -0.41], 0.06, 0.11, DARK, [0, 0, Math.PI / 2]));
    for (let k = -1; k <= 1; k += 1) {
      add('нога', `палец ${sfx}${k + 2}`, `backPaw${sfx}`,
        box([x + k * 0.05, 0.02, -0.29], [0.042, 0.055, 0.16], k === 0 ? BONE : STEEL));
    }
  }

  n.rebuild(false);
  d.state.selectedOpId = null;
  d.setGizmoMode(null);
  d.refreshProperties();
  const g = n.fields[0]?.geometry;
  const tris = g ? Math.round(Math.min(g.getAttribute('position').count, g.drawRange.count) / 3) : 0;
  return {
    ops: ops.length, tris, skinTris: skin?.triangles ?? 0, res: n.resolution,
    nodes: spec.nodes.length, bones: skin?.bones.length ?? 0,
  };
}
