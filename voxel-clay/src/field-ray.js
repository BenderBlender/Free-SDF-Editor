import * as THREE from 'three';
import { ISO } from './clay.js';

// Попадание пера по полю, без сетки.
//
// Раньше луч бил по треугольникам marching cubes: точка попадания зависела от
// тесселяции, а нормаль — от усреднённых нормалей вершин. Теперь, когда в кадре
// нет треугольников, и попадание считается по тому же полю, которое видит
// шейдер: трилинейная выборка, половинные шаги ячейки, бисекция на смене знака.
// Точка и нормаль получаются точнее, чем у меша, и не требуют полигонизации.

const MAX_STEPS = 512;

function sampleGrid(data, n, gx, gy, gz) {
  let x0 = Math.floor(gx);
  let y0 = Math.floor(gy);
  let z0 = Math.floor(gz);
  if (x0 < 0) x0 = 0; else if (x0 > n - 2) x0 = n - 2;
  if (y0 < 0) y0 = 0; else if (y0 > n - 2) y0 = n - 2;
  if (z0 < 0) z0 = 0; else if (z0 > n - 2) z0 = n - 2;
  const fx = gx - x0;
  const fy = gy - y0;
  const fz = gz - z0;
  const x1 = x0 + 1;
  const y1 = y0 + 1;
  const z1 = z0 + 1;
  const c000 = data[x0 + n * y0 + n * n * z0];
  const c100 = data[x1 + n * y0 + n * n * z0];
  const c010 = data[x0 + n * y1 + n * n * z0];
  const c110 = data[x1 + n * y1 + n * n * z0];
  const c001 = data[x0 + n * y0 + n * n * z1];
  const c101 = data[x1 + n * y0 + n * n * z1];
  const c011 = data[x0 + n * y1 + n * n * z1];
  const c111 = data[x1 + n * y1 + n * n * z1];
  const c00 = c000 + (c100 - c000) * fx;
  const c10 = c010 + (c110 - c010) * fx;
  const c01 = c001 + (c101 - c001) * fx;
  const c11 = c011 + (c111 - c011) * fx;
  const c0 = c00 + (c10 - c00) * fy;
  const c1 = c01 + (c11 - c01) * fy;
  return c0 + (c1 - c0) * fz;
}

// Значение в точке локального пространства поля (-1..1 по осям).
function valueAt(field, x, y, z) {
  const n = field.size;
  // Отсчёт i стоит в -1 + 2i/N, значит индекс = (p+1)/2*N - 0.5.
  const gx = ((x + 1) * 0.5) * n - 0.5;
  const gy = ((y + 1) * 0.5) * n - 0.5;
  const gz = ((z + 1) * 0.5) * n - 0.5;
  return sampleGrid(field.field, n, gx, gy, gz);
}

export function raycastField(field, ray) {
  const n = field.size;
  if (!n || !field.field) return null;

  field.updateWorldMatrix(true, false);
  const inverse = new THREE.Matrix4().copy(field.matrixWorld).invert();
  const origin = ray.origin.clone().applyMatrix4(inverse);
  const direction = ray.direction.clone().transformDirection(inverse);

  // Коробка отсчётов: за её пределами поля нет, там выборка упирается в край.
  const limit = 1 - 2 / n;
  let tEnter = 0;
  let tExit = Infinity;
  const axes = ['x', 'y', 'z'];
  for (const axis of axes) {
    const o = origin[axis];
    const d = direction[axis];
    if (Math.abs(d) < 1e-9) {
      if (o < -1 || o > limit) return null;
      continue;
    }
    let t0 = (-1 - o) / d;
    let t1 = (limit - o) / d;
    if (t0 > t1) { const swap = t0; t0 = t1; t1 = swap; }
    if (t0 > tEnter) tEnter = t0;
    if (t1 < tExit) tExit = t1;
    if (tEnter > tExit) return null;
  }

  const step = 1 / n;
  const point = new THREE.Vector3();
  let previous = valueAt(field, origin.x + direction.x * tEnter, origin.y + direction.y * tEnter, origin.z + direction.z * tEnter) - ISO;
  if (previous > 0) {
    // Амплитудное поле: внутри ВЫШЕ ISO. Луч стартует внутри глины —
    // попаданием считаем вход в объём.
    point.copy(origin).addScaledVector(direction, tEnter);
    return finish(field, inverse, point, ray, true);
  }

  let t = tEnter;
  for (let i = 0; i < MAX_STEPS && t < tExit; i += 1) {
    const next = Math.min(t + step, tExit);
    const value = valueAt(
      field,
      origin.x + direction.x * next,
      origin.y + direction.y * next,
      origin.z + direction.z * next,
    ) - ISO;
    if (value > 0) {
      let lo = t;
      let hi = next;
      for (let k = 0; k < 8; k += 1) {
        const mid = (lo + hi) * 0.5;
        const v = valueAt(
          field,
          origin.x + direction.x * mid,
          origin.y + direction.y * mid,
          origin.z + direction.z * mid,
        ) - ISO;
        if (v > 0) hi = mid; else lo = mid;
      }
      point.copy(origin).addScaledVector(direction, (lo + hi) * 0.5);
      return finish(field, inverse, point, ray, false);
    }
    previous = value;
    t = next;
  }
  return null;
}

function finish(field, inverse, localPoint, ray, inside) {
  const h = 1 / field.size;
  const gx = valueAt(field, localPoint.x + h, localPoint.y, localPoint.z)
    - valueAt(field, localPoint.x - h, localPoint.y, localPoint.z);
  const gy = valueAt(field, localPoint.x, localPoint.y + h, localPoint.z)
    - valueAt(field, localPoint.x, localPoint.y - h, localPoint.z);
  const gz = valueAt(field, localPoint.x, localPoint.y, localPoint.z + h)
    - valueAt(field, localPoint.x, localPoint.y, localPoint.z - h);
  // Амплитуда растёт внутрь, значит наружная нормаль — против градиента.
  const normal = new THREE.Vector3(-gx, -gy, -gz);
  if (inside) normal.negate();
  if (normal.lengthSq() < 1e-20) normal.set(0, 1, 0);
  normal.normalize();

  const world = localPoint.clone().applyMatrix4(field.matrixWorld);
  const normalMatrix = new THREE.Matrix3().getNormalMatrix(field.matrixWorld);
  normal.applyMatrix3(normalMatrix).normalize();
  return {
    point: world,
    normal,
    distance: world.distanceTo(ray.origin),
    local: localPoint.clone(),
  };
}
