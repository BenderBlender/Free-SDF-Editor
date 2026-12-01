// Робот №2 — тот же бипедальный мех, но инструментом после первой итерации.
//
// Что изменилось в пакете по итогам робота №1:
//   * появился `disc` — прямое ядро тела вращения (раньше стыки собирались
//     через `lathe`, который штампует шарики по контуру и давал кольцо с дырой);
//   * появился `seam` — плита в режиме «вычесть»: канавка между деталями
//     одной операцией, а не коробкой, которую надо вручную переключить;
//   * сетка под мелкую деталь теперь считается и для коробки с цилиндром,
//     а не только для трубки.
//
// Список деталей (как заголовок build.py в anymachine):
//   таз, пояс, корпус, грудная и спинная плиты, три шва на корпусе, шея,
//   голова, визор-шов, антенна; на каждую сторону: ступица плеча, под,
//   плечо, локоть, предплечье, кисть, палец; ступица бедра, бедро, колено,
//   голень, стопа, носок, два поршня.
import * as THREE from 'three';

const V = THREE.Vector3;

function frameAt(pos, rot = [0, 0, 0]) {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rot[0] || 0, rot[1] || 0, rot[2] || 0, 'YXZ'));
  m.compose(new V(pos[0], pos[1], pos[2]), q, new V(1, 1, 1));
  return m;
}

function op(type, pos, extra = {}, rot = [0, 0, 0]) {
  return {
    id: `r2-${type}-${Math.random().toString(36).slice(2, 8)}`,
    type,
    mode: 'union',
    sign: 1,
    hardness: 0.66,
    strengthFactor: 1.05,
    blend: 0,
    frame: frameAt(pos, rot),
    ...extra,
  };
}

const box = (pos, size, rot = [0, 0, 0]) =>
  op('box', pos, { size: { w: size[0], h: size[1], d: size[2] }, radius: 0 }, rot);

// Канавка: плита поперёк детали, режим «вычесть».
const seam = (pos, size, rot = [0, 0, 0]) =>
  op('box', pos, { mode: 'subtract', sign: -1, hardness: 0.94, size: { w: size[0], h: size[1], d: size[2] }, radius: 0 }, rot);

// Ступица: теперь настоящий цилиндр. Ось по умолчанию Y, поворот — рамкой.
const hub = (pos, radius, height, rot = [0, 0, 0], bevel = 0.14) =>
  op('disc', pos, { radius, height, bevel }, rot);

const rod = (p0, p1, radius) =>
  op('tube', [0, 0, 0], {
    points: [new V(...p0), new V(...p1)],
    radius: radius * 2,
    profile: null,
    flatness: 1,
    ribs: null,
    pipe: null,
    ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
  });

export function build(d) {
  const n = d.nodeScene.selectedNode;
  n.ops.length = 0;
  n.maskOps.length = 0;
  n.resolution = 128;

  const ops = [];
  const side = (sign) => {
    // --- нога: бедро → колено → голень → стопа
    ops.push(hub([sign * 0.155, -0.30, 0], 0.105, 0.13, [0, 0, Math.PI / 2]));   // ступица бедра
    ops.push(box([sign * 0.175, -0.455, 0.005], [0.15, 0.26, 0.17]));            // бедро
    ops.push(seam([sign * 0.175, -0.455, 0.005], [0.20, 0.018, 0.22]));          // шов на бедре
    ops.push(hub([sign * 0.185, -0.615, 0.01], 0.095, 0.125, [0, 0, Math.PI / 2])); // колено
    ops.push(box([sign * 0.19, -0.755, 0.015], [0.125, 0.24, 0.15]));            // голень
    ops.push(hub([sign * 0.19, -0.895, 0.02], 0.07, 0.10, [0, 0, Math.PI / 2])); // голеностоп
    ops.push(box([sign * 0.19, -0.955, 0.075], [0.16, 0.075, 0.30]));            // стопа
    ops.push(box([sign * 0.19, -0.985, 0.215], [0.14, 0.045, 0.09]));            // носок
    ops.push(rod([sign * 0.115, -0.50, -0.085], [sign * 0.13, -0.72, -0.085], 0.022)); // поршень сзади
    ops.push(rod([sign * 0.235, -0.52, -0.06], [sign * 0.245, -0.70, -0.06], 0.016));  // шток

    // --- рука: ступица → под → плечо → локоть → предплечье → кисть
    ops.push(hub([sign * 0.315, 0.15, 0], 0.10, 0.14, [0, 0, Math.PI / 2]));     // ступица плеча
    ops.push(box([sign * 0.33, 0.145, 0], [0.14, 0.18, 0.22]));                  // плечевой под
    ops.push(box([sign * 0.375, -0.015, 0.005], [0.105, 0.24, 0.13], [0, 0, sign * 0.04])); // плечо
    ops.push(hub([sign * 0.39, -0.145, 0.01], 0.075, 0.10, [0, 0, Math.PI / 2])); // локоть
    ops.push(box([sign * 0.405, -0.285, 0.015], [0.095, 0.22, 0.115]));          // предплечье
    ops.push(seam([sign * 0.405, -0.285, 0.015], [0.13, 0.016, 0.15]));          // шов на предплечье
    ops.push(box([sign * 0.415, -0.425, 0.02], [0.10, 0.085, 0.13]));            // кисть
    ops.push(box([sign * 0.415, -0.485, 0.055], [0.09, 0.055, 0.055]));          // палец
  };
  side(-1);
  side(1);

  // --- корпус
  ops.push(box([0, -0.30, 0], [0.28, 0.15, 0.22]));                              // таз
  ops.push(box([0, -0.20, 0], [0.18, 0.10, 0.16]));                              // пояс
  ops.push(box([0, 0.015, 0], [0.32, 0.38, 0.28]));                              // корпус
  ops.push(box([0, 0.06, 0.15], [0.26, 0.26, 0.055]));                           // грудь
  ops.push(box([0, 0.00, -0.155], [0.24, 0.28, 0.055]));                         // спина
  ops.push(seam([0, -0.115, 0], [0.36, 0.016, 0.32]));                           // шов под грудиной
  ops.push(seam([0, 0.015, 0], [0.36, 0.016, 0.32]));                            // шов посередине
  ops.push(seam([0, 0.13, 0], [0.36, 0.016, 0.32]));                             // шов над грудиной
  ops.push(seam([0, 0.06, 0.15], [0.022, 0.24, 0.10]));                          // вертикальный шов на груди
  ops.push(rod([-0.15, 0.235, 0.10], [0.15, 0.235, 0.10], 0.018));               // воротник
  ops.push(box([0, 0.255, 0], [0.13, 0.09, 0.13]));                              // шея
  ops.push(box([0, 0.385, 0.01], [0.25, 0.17, 0.22]));                           // голова
  ops.push(seam([0, 0.385, 0.125], [0.27, 0.022, 0.09]));                        // визор
  ops.push(box([0, 0.385, -0.10], [0.20, 0.13, 0.05]));                          // затылок
  ops.push(box([0, 0.485, -0.01], [0.15, 0.04, 0.13]));                          // макушка
  ops.push(rod([0.075, 0.50, -0.05], [0.10, 0.63, -0.075], 0.011));              // антенна

  n.ops.push(...ops);
  n.rebuild(false);

  d.state.selectedOpId = null;
  d.setGizmoMode(null);
  d.camera.position.set(1.30, 0.12, 1.70);
  d.controls.target.set(0, -0.32, 0);
  d.controls.update();

  const g = n.fields[0]?.geometry;
  const tris = g ? Math.round(Math.min(g.getAttribute('position').count, g.drawRange.count) / 3) : 0;
  return { ops: ops.length, tris, res: n.resolution };
}
