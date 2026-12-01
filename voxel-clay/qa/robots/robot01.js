// Робот №1 — бипедальный мех, как в эталонном ролике.
// Собирается ТОЛЬКО тем, что есть в пакете на сегодня: box / panel / tube / lathe.
// Никаких обходных путей: если деталь приходится собирать вручную из десяти
// операций — это и есть найденный недостаток, его записываем в отчёт.
import * as THREE from 'three';

const M = new THREE.Matrix4();
const V = THREE.Vector3;

function frameAt(pos, rotY = 0, rotX = 0, rotZ = 0) {
  const m = new THREE.Matrix4();
  const q = new THREE.Quaternion().setFromEuler(new THREE.Euler(rotX, rotY, rotZ, 'YXZ'));
  m.compose(new V(pos[0], pos[1], pos[2]), q, new V(1, 1, 1));
  return m;
}

function op(type, pos, extra = {}, rot = [0, 0, 0]) {
  return {
    id: `r1-${type}-${Math.random().toString(36).slice(2, 8)}`,
    type,
    mode: 'union',
    sign: 1,
    hardness: 0.62,
    strengthFactor: 1.05,
    blend: 0,
    frame: frameAt(pos, rot[1] || 0, rot[0] || 0, rot[2] || 0),
    ...extra,
  };
}

// Коробка: прямой бокс, скруглённый по рёбрам радиусом radius.
const box = (pos, size, radius = 0.02, rot = [0, 0, 0]) =>
  op('box', pos, { size: { w: size[0], h: size[1], d: size[2] }, radius }, rot);

// Цилиндр: труба из двух точек с плоскими торцами. Радиус задаётся полный.
function cyl(p0, p1, radius, extra = {}) {
  const a = new V(...p0);
  const b = new V(...p1);
  return op('tube', [0, 0, 0], {
    points: [a, b],
    radius: radius * 2,
    profile: null,
    flatness: 1,
    ribs: null,
    pipe: null,
    ends: { a: { cap: 'flat' }, b: { cap: 'flat' } },
    ...extra,
  });
}

// Тело вращения вдоль оси Y в своей точке: диски, шкивы, ступицы.
const disc = (pos, radius, height, rot = [0, 0, 0]) =>
  op('lathe', pos, {
    radius: radius * 0.35,
    profile: [{ y: -height / 2, r: radius }, { y: -height / 2 + 0.006, r: radius }, { y: height / 2 - 0.006, r: radius }, { y: height / 2, r: radius }],
  }, rot);

export function build(d) {
  const n = d.nodeScene.selectedNode;
  n.ops.length = 0;
  n.maskOps.length = 0;
  n.resolution = 128;

  const ops = [];
  const mirror = (sign) => {
    // Все парные детали строятся одной функцией с знаком: так левая и правая
    // половины не разъезжаются, а симметрия не зависит от флага кисти.
    // ПЕЛВИС и торс — по центру.
    ops.push(box([sign * 0.17, -0.34, 0], [0.16, 0.20, 0.22], 0.03, [0, 0, sign * 0.06])); // бедро-шарнир
    ops.push(disc([sign * 0.17, -0.34, 0], 0.115, 0.10, [0, 0, Math.PI / 2]));             // ось бедра
    ops.push(box([sign * 0.19, -0.55, 0.01], [0.15, 0.26, 0.18], 0.03, [0, 0, sign * 0.02])); // бедро
    ops.push(disc([sign * 0.20, -0.70, 0.01], 0.10, 0.115, [0, 0, Math.PI / 2]));          // колено
    ops.push(box([sign * 0.20, -0.84, 0.02], [0.13, 0.24, 0.16], 0.025));                   // голень
    ops.push(box([sign * 0.20, -0.955, 0.06], [0.17, 0.07, 0.30], 0.025));                  // ступня
    ops.push(cyl([sign * 0.20, -0.98, 0.20], [sign * 0.20, -0.90, 0.24], 0.035));           // носок
    ops.push(cyl([sign * 0.135, -0.60, -0.09], [sign * 0.145, -0.80, -0.09], 0.028));       // гидравлика сзади
    ops.push(box([sign * 0.32, 0.20, 0], [0.17, 0.20, 0.26], 0.035, [0, 0, -sign * 0.10])); // плечевой под
    ops.push(disc([sign * 0.33, 0.20, 0], 0.115, 0.13, [0, 0, Math.PI / 2]));               // ось плеча
    ops.push(box([sign * 0.37, 0.02, 0], [0.115, 0.24, 0.14], 0.025, [0, 0, sign * 0.05])); // плечо
    ops.push(disc([sign * 0.39, -0.11, 0], 0.085, 0.10, [0, 0, Math.PI / 2]));              // локоть
    ops.push(box([sign * 0.41, -0.25, 0.01], [0.10, 0.22, 0.12], 0.022));                   // предплечье
    ops.push(box([sign * 0.42, -0.39, 0.02], [0.11, 0.09, 0.14], 0.02));                    // кисть
    ops.push(box([sign * 0.42, -0.45, 0.06], [0.10, 0.06, 0.06], 0.015));                   // палец
  };
  mirror(-1);
  mirror(1);

  // Таз, торс, грудь, голова — по центру.
  ops.push(box([0, -0.33, 0], [0.30, 0.16, 0.24], 0.035));        // таз
  ops.push(box([0, -0.21, 0], [0.20, 0.12, 0.18], 0.03));         // пояс
  ops.push(box([0, 0.01, 0], [0.34, 0.40, 0.30], 0.04));          // корпус
  ops.push(box([0, 0.06, 0.16], [0.28, 0.28, 0.06], 0.03));       // грудная плита
  ops.push(box([0, -0.02, -0.17], [0.26, 0.30, 0.06], 0.03));     // спинная плита
  ops.push(box([0, 0.25, 0], [0.14, 0.10, 0.14], 0.025));         // шея
  ops.push(box([0, 0.38, 0.01], [0.26, 0.18, 0.24], 0.035));      // голова
  ops.push(box([0, 0.38, 0.13], [0.20, 0.07, 0.03], 0.012));      // визор
  ops.push(box([0, 0.49, -0.02], [0.16, 0.05, 0.14], 0.02));      // макушка
  ops.push(cyl([0.08, 0.50, -0.06], [0.10, 0.66, -0.09], 0.012)); // антенна

  // Витые детали: рёбра на корпусе, чтобы силуэт не был гладкой коробкой.
  for (let i = 0; i < 3; i += 1) {
    ops.push(box([0, -0.10 + i * 0.10, 0.185], [0.24, 0.03, 0.03], 0.012));
  }
  ops.push(cyl([-0.14, 0.30, 0.10], [0.14, 0.30, 0.10], 0.022));  // воротник

  n.ops.push(...ops);
  n.rebuild(false);

  d.state.selectedOpId = null;
  d.setGizmoMode(null);
  d.camera.position.set(1.35, 0.15, 1.75);
  d.controls.target.set(0, -0.30, 0);
  d.controls.update();

  const g = n.fields[0]?.geometry;
  const tris = g ? Math.round(Math.min(g.getAttribute('position').count, g.drawRange.count) / 3) : 0;
  return { ops: ops.length, tris, res: n.resolution };
}
