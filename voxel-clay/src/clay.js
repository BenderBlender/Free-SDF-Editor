import * as THREE from 'three';
import { MarchingCubes } from 'three/examples/jsm/objects/MarchingCubes.js';

export const ISO = 80;
export const BASE_RADIUS = 0.2;

// A node field is larger than the node cube: the extra room is brush headroom
// (a stamp as big as the model cannot be applied at the surface if the field
// ends where the model does). Kernels receive node-space coordinates, while the
// marching-cubes grid always spans its own local -1..1, so every kernel converts
// with the field's half extent before touching the cell array.
export const FIELD_EXTENT = 2.4;
export const FIELD_HALF = FIELD_EXTENT / 2;

// Brick evaluation maps a small region onto the kernel's -1..1 box, so a
// node-space radius becomes much larger in brick-local units. The clamp is a
// safety net against a runaway brush, not a modelling limit: a brick field can
// raise it explicitly. Dense node fields keep the historical 1.2 ceiling.
function radiusLimit(field, fallback) {
  return field?.userData?.maxRadius ?? fallback;
}

const CLAY_COLOR = new THREE.Color('#b7c0cc');

// Combine modes, borrowed from Substance 3D Modeler's primitive workflow:
// union / subtract / intersect, plus a smooth (blended) seam. `sign` stays as
// the legacy field so old projects keep working.
export function opMode(op) {
  if (op.mode) return op.mode;
  return (op.sign ?? 1) >= 0 ? 'union' : 'subtract';
}

// Merges one kernel sample into the field. `blend` is the width of the smooth
// seam in ISO units; at 0 this is a plain max/min and nothing changes.
export function mergeValue(current, value, mode, blend) {
  if (mode === 'subtract') return current - value;
  if (mode === 'intersect') {
    if (!blend) return current < value ? current : value;
    const h = THREE.MathUtils.clamp(0.5 + 0.5 * (value - current) / blend, 0, 1);
    return current * h + value * (1 - h) - blend * h * (1 - h);
  }
  if (!blend) return value > current ? value : current;
  const h = THREE.MathUtils.clamp(0.5 + 0.5 * (current - value) / blend, 0, 1);
  return current * h + value * (1 - h) + blend * h * (1 - h);
}

export function pressureCurve(p, preset = 'organic') {
  const v = THREE.MathUtils.clamp(p, 0, 1);
  const threeZone =
    v <= 0.2
      ? (0.15 * v) / 0.2
      : v <= 0.7
        ? 0.15 + (0.7 * (v - 0.2)) / 0.5
        : 0.85 + (0.15 * (v - 0.7)) / 0.3;

  if (preset === 'hard') {
    const compressedMid = v <= 0.2 ? threeZone : v <= 0.7 ? 0.15 + (0.45 * (v - 0.2)) / 0.5 : 0.6 + (0.4 * (v - 0.7)) / 0.3;
    return THREE.MathUtils.clamp(compressedMid, 0, 1);
  }
  return threeZone;
}

// Falloff profiles, after Modeler's brush falloff curves. `distance` is
// normalised to the brush radius: 0 at the centre, 1 at the rim. Hardness stays
// the per-brush exponent; the curve is the global shape of the shoulder.
export function falloffCurve(distance, curve = 'smooth') {
  const x = THREE.MathUtils.clamp(distance, 0, 1);
  const u = 1 - x;
  switch (curve) {
    // Smooth transition from the centre, with a visible step where it ends.
    case 'smoothstep': return u * u * (3 - 2 * u);
    // Keeps its strength towards the rim, then drops quickly.
    case 'smoothout': {
      const s = Math.sqrt(u);
      return s * s * (3 - 2 * s);
    }
    // Strongest at the exact centre, falls away to a point.
    case 'sharp': return u * u * u * u;
    // Constant falloff: a point with a step at the rim.
    case 'linear': return u;
    // Fully smooth, no stepping anywhere.
    case 'smooth':
    default: return 0.5 - 0.5 * Math.cos(Math.PI * u);
  }
}

export function brushParams(pressure, preset = 'organic', baseRadius = BASE_RADIUS) {  const curve = pressureCurve(pressure, preset);
  const organic = preset !== 'hard';
  const radiusFactor = organic ? 0.5 + 0.65 * curve : 0.42 + 0.5 * curve;
  const strengthFactor = organic ? 0.45 + 0.85 * curve : 0.35 + 0.7 * curve;
  return {
    radius: THREE.MathUtils.clamp(baseRadius * radiusFactor, 0.018, 0.42),
    strengthFactor,
  };
}

export function clayMaterial() {
  return new THREE.MeshPhysicalMaterial({
    color: 0xffffff,
    vertexColors: true,
    roughness: 0.62,
    metalness: 0.06,
    clearcoat: 0.28,
    clearcoatRoughness: 0.55,
    side: THREE.DoubleSide,
  });
}

export function createField(resolution, material) {
  const field = new MarchingCubes(resolution, material, false, true, 160000);
  field.isolation = ISO;
  field.enableUvs = false;
  field.enableColors = true;
  field.castShadow = true;
  field.receiveShadow = true;
  field.userData.isClayField = true;
  return field;
}

function matrixScale(matrix) {
  const scale = new THREE.Vector3();
  matrix.decompose(new THREE.Vector3(), new THREE.Quaternion(), scale);
  return Math.max(Math.abs(scale.x), Math.abs(scale.y), Math.abs(scale.z)) || 1;
}

// Профиль кисти считается один раз на 1024 отсчёта по d² и дальше берётся
// индексом. Замер (qa/bench-realistic.mjs, секция 8): Math.pow + Math.sqrt на
// 262144 ячейках стоят 8.2 мс, таблица — 0.7 мс. На штрихе из 20 шаров это
// разница между 188 и 105 мс, поэтому таблица кэшируется по (power, curve).
const PROFILE_SAMPLES = 1024;
const PROFILE_LAST = PROFILE_SAMPLES - 1;
const profileCache = new Map();

function profileTable(power, curve) {
  const key = curve ? `c:${curve}` : `p:${power.toFixed(3)}`;
  const cached = profileCache.get(key);
  if (cached) return cached;
  const table = new Float32Array(PROFILE_SAMPLES);
  for (let i = 0; i < PROFILE_SAMPLES; i += 1) {
    const d2 = i / PROFILE_LAST;
    table[i] = curve ? falloffCurve(Math.sqrt(d2), curve) : Math.pow(1 - d2, power);
  }
  profileCache.set(key, table);
  return table;
}

function stampBall(field, point, radius, sign, strengthFactor, hardness = 0.6, color = null, mode = null, blend = 0, curve = null) {
  // Bounded clay kernel in field space (0..1 across the field, mesh is -1..1).
  // Constructive stamps combine with max() (a real union), which keeps a dense
  // chain of stamps a smooth swept surface instead of a chain of bubbles, and
  // keeps the surface from escaping the marching-cubes bounds. Carve stamps
  // subtract, so they cut into whatever the union produced.
  const r = THREE.MathUtils.clamp(radius, 0.012, radiusLimit(field, 1.2));
  const size = field.size;
  const data = field.field;
  const palette = field.palette;
  // Points arrive in field-local space (-1..1, the marching-cubes box), and so
  // does the radius: the frame that produced them already carries the brick
  // scale. Converting with a node-space half extent here used to double-scale
  // every stamp inside a sub-brick.
  const bx = ((point.x + 1) / 2) * size;
  const by = ((point.y + 1) / 2) * size;
  const bz = ((point.z + 1) / 2) * size;

  const h = THREE.MathUtils.clamp(hardness, 0.05, 1);
  const influence = 1.18 + 0.3 * (1 - h);
  // Kernel sizes are field-local; cell distances below are grid-space.
  const reach = (r / 2) * influence;
  const rGrid = reach * size;
  if (rGrid < 0.75) return;

  // Hardness = profile exponent: hard brushes have a flat plateau with a crisp
  // shoulder, soft brushes a gentle dome. The iso surface always lands at r.
  const power = 1.1 + 1.9 * h;
  const table = profileTable(power, curve);
  // Amplitude is calibrated so the iso surface sits on the brush radius. A
  // curve that already reaches ~0 at the rim would demand an absurd amplitude
  // and the sealing pass would flatten it, so the calibration is capped.
  const isoFalloff = Math.max(table[Math.min(PROFILE_LAST, ((1 / (influence * influence)) * PROFILE_LAST) | 0)], 1 / 8);
  const amplitude = (ISO / isoFalloff) * THREE.MathUtils.clamp(strengthFactor, 0.05, 2.4);
  const ballColor = color ? new THREE.Color(color) : CLAY_COLOR;

  // Вес цвета зависит только от d², как и профиль, поэтому считается той же
  // таблицей: 1024 отсчёта на штамп вместо Math.pow в каждой ячейке.
  const colorTable = new Float32Array(PROFILE_SAMPLES);
  for (let i = 0; i < PROFILE_SAMPLES; i += 1) {
    colorTable[i] = Math.pow(Math.min(1, (amplitude * table[i]) / ISO), 3);
  }

  const minX = Math.max(1, Math.floor(bx - rGrid));
  const maxX = Math.min(size - 2, Math.ceil(bx + rGrid));
  const minY = Math.max(1, Math.floor(by - rGrid));
  const maxY = Math.min(size - 2, Math.ceil(by + rGrid));
  const minZ = Math.max(1, Math.floor(bz - rGrid));
  const maxZ = Math.min(size - 2, Math.ceil(bz + rGrid));
  const invReach2 = 1 / (reach * reach);
  const size2 = size * size;

  for (let z = minZ; z <= maxZ; z += 1) {
    const dz = (z - bz) / size;
    const dz2 = dz * dz;
    for (let y = minY; y <= maxY; y += 1) {
      const dy = (y - by) / size;
      const dyz2 = dz2 + dy * dy;
      const rowOffset = size2 * z + size * y;
      for (let x = minX; x <= maxX; x += 1) {
        const dx = (x - bx) / size;
        const d2 = (dyz2 + dx * dx) * invReach2;
        if (d2 >= 1) continue;
        const ti = (d2 * PROFILE_LAST) | 0;
        const value = amplitude * table[ti];
        const idx = rowOffset + x;
        data[idx] = mergeValue(data[idx], value, mode || (sign > 0 ? 'union' : 'subtract'), blend);

        // Color weight peaks at the iso surface so a stroke shows the brush
        // color at full strength instead of a faint fraction of it.
        // Cube the weight so the colour stays a patch at the surface instead of
        // bleeding through the whole kernel footprint.
        const weight = colorTable[ti];
        const p3 = idx * 3;
        palette[p3] += ballColor.r * weight;
        palette[p3 + 1] += ballColor.g * weight;
        palette[p3 + 2] += ballColor.b * weight;
      }
    }
  }
}

function transformedPoints(op) {
  const frame = op.frame || new THREE.Matrix4();
  const scale = matrixScale(frame);
  return {
    scale,
    map: (v) => new THREE.Vector3(v.x, v.y, v.z).applyMatrix4(frame),
  };
}

function applyBlob(field, op) {
  const { map, scale } = transformedPoints(op);
  const p = map(op.center || new THREE.Vector3());
  stampBall(field, p, op.radius * scale, op.sign, op.strengthFactor ?? 1, op.hardness, op.color, opMode(op), op.blend ?? 0, op.curve);
}

// --- Трубка как сплайн с профилем -----------------------------------------
//
// Раньше трубка была цепочкой шаров с жёстким сужением к концам: радиус по
// длине не управлялся, концы всегда скруглённые, и «универсальную трубку с
// раструбами и ровной серединой» из неё было не собрать.
//
// Теперь это отдельное ядро: путь (Catmull-Rom) + профиль толщины вдоль него +
// сечение + концевые плоскости. Считается по расстоянию до осевой линии, а не
// суммой шаров, поэтому радиус честно одинаковый по всей длине, раструбы
// плавные, а торец — плоскость, а не полусфера.

const TUBE_PROFILE_DEFAULT = [{ t: 0, r: 1 }, { t: 0.5, r: 1 }, { t: 1, r: 1 }];

// Профиль толщины: доля от базового радиуса вдоль длины. Catmull-Rom, чтобы
// раструб был плавным, а не изломом на узле.
export function tubeProfileAt(profile, t) {
  const list = profile && profile.length >= 2 ? profile : TUBE_PROFILE_DEFAULT;
  const clamped = THREE.MathUtils.clamp(t, 0, 1);
  const n = list.length;
  let i = 0;
  while (i < n - 2 && clamped > list[i + 1].t) i += 1;
  const p0 = list[Math.max(0, i - 1)];
  const p1 = list[i];
  const p2 = list[i + 1];
  const p3 = list[Math.min(n - 1, i + 2)];
  const span = Math.max(p2.t - p1.t, 1e-5);
  const s = (clamped - p1.t) / span;
  const s2 = s * s;
  const s3 = s2 * s;
  const value = 0.5 * (
    2 * p1.r
    + (-p0.r + p2.r) * s
    + (2 * p0.r - 5 * p1.r + 4 * p2.r - p3.r) * s2
    + (-p0.r + 3 * p1.r - 3 * p2.r + p3.r) * s3
  );
  return Math.max(0.02, value);
}

// Гофра: множитель радиуса вдоль длины. Гребни считаются по t, поэтому шаг
// гофры равномерный по всей трубке, а не по длине сегмента.
function tubeRibFactor(ribs, t) {
  const count = ribs?.count ?? 0;
  if (!count) return 1;
  const depth = THREE.MathUtils.clamp(ribs.depth ?? 0.18, 0, 0.8);
  return 1 + depth * Math.sin(Math.PI * 2 * count * t);
}

// Плоскость торца. Нормаль всегда смотрит НАРУЖУ трубки: тогда рез — это
// max(sd, dot(p - точка, нормаль)), одинаково для обоих концов.
// Угол 0 — рез поперёк, 35° — косой срез, как на наброске.
function tubeEndPlane(samples, atStart, angleDeg) {
  const last = samples.length - 1;
  const index = atStart ? 0 : last;
  const neighbour = atStart ? 1 : last - 1;
  const point = samples[index].p;
  const tangent = samples[neighbour].p.clone().sub(point);
  if (tangent.lengthSq() < 1e-9) tangent.set(0, 1, 0);
  tangent.normalize();
  // На старте касательная смотрит внутрь трубки, на конце — тоже внутрь
  // (считается от последней выборки к предпоследней), поэтому наружу — минус.
  const outward = tangent.multiplyScalar(-1);
  const angle = THREE.MathUtils.degToRad(angleDeg || 0);
  if (!angle) return { point, normal: outward };
  const axis = Math.abs(outward.y) > 0.92 ? new THREE.Vector3(1, 0, 0) : new THREE.Vector3(0, 1, 0);
  const binormal = new THREE.Vector3().crossVectors(outward, axis).normalize();
  const normal = outward.clone().applyAxisAngle(binormal, angle).normalize();
  return { point, normal };
}

// Буферы промежуточных расстояний: пересчитываются на каждую трубку, но
// выделяются один раз. Без них каждая ячейка перебирала бы все сегменты.
let tubeScratch = { size: 0, distance: null, param: null };

function tubeScratchFor(size) {
  if (tubeScratch.size !== size || !tubeScratch.distance) {
    tubeScratch = {
      size,
      distance: new Float32Array(size * size * size),
      // Не радиус, а параметр t ближайшей точки оси: радиус считается из него
      // один раз на ячейку, в проходе 2.
      param: new Float32Array(size * size * size),
    };
  }
  return tubeScratch;
}

// ---------------------------------------------------------------------------
// Путь трубы: прямые участки и крутые отводы.
//
// Catmull-Rom сглаживает всё. Три точки дают банан, а трубопровод состоит из
// прямых кусков, соединённых короткими отводами: характерность пайпа именно в
// том, что изгиб короткий, а прямая длинная. Поэтому у трубы свой путь —
// ломаная, где каждый внутренний угол заменён дугой заданного радиуса.
// Сплайн остаётся для органики: у трубки и трубы разные языки формы.
// ---------------------------------------------------------------------------
export class PipePath {
  constructor(points, fillet = 0.05) {
    this.dense = [];
    this.cum = [0];
    this.corners = [];
    this.length = 0;
    this.build(points, fillet);
  }

  build(points, fillet) {
    const pts = [];
    for (const p of points) {
      const last = pts[pts.length - 1];
      if (!last || last.distanceToSquared(p) > 1e-12) pts.push(p.clone());
    }
    if (pts.length < 2) {
      this.dense = pts.length ? [pts[0].clone(), pts[0].clone()] : [new THREE.Vector3(), new THREE.Vector3()];
      this.cum = [0, 0];
      return;
    }

    const dense = [];
    const push = (p) => {
      const last = dense[dense.length - 1];
      if (last && last.distanceToSquared(p) < 1e-12) return;
      dense.push(p.clone());
    };
    const dirIn = new THREE.Vector3();
    const dirOut = new THREE.Vector3();
    const inward = new THREE.Vector3();
    const cornerPoints = [];

    push(pts[0]);
    for (let i = 1; i < pts.length - 1; i += 1) {
      const prev = pts[i - 1];
      const vertex = pts[i];
      const next = pts[i + 1];
      dirIn.subVectors(vertex, prev);
      dirOut.subVectors(next, vertex);
      const lenIn = dirIn.length();
      const lenOut = dirOut.length();
      if (lenIn < 1e-9 || lenOut < 1e-9) { push(vertex); continue; }
      dirIn.divideScalar(lenIn);
      dirOut.divideScalar(lenOut);
      const phi = Math.acos(THREE.MathUtils.clamp(dirIn.dot(dirOut), -1, 1));
      // Почти прямая: отвод не нужен, точка остаётся вершиной ломаной.
      if (phi < 0.02) { push(vertex); continue; }

      // Касательные точки не должны вылезать за половину соседних участков:
      // иначе два соседних отвода наедут друг на друга.
      const half = Math.tan(phi / 2);
      const d = Math.min(fillet / half, lenIn * 0.5, lenOut * 0.5);
      const radius = d * half;
      const a = vertex.clone().addScaledVector(dirIn, -d);
      const b = vertex.clone().addScaledVector(dirOut, d);
      // Центр дуги — на расстоянии R по нормали внутрь поворота, а не по
      // биссектрисе: биссектриса даёт R/sin(φ/2), и для прямого угла центр
      // уезжает вдвое дальше, чем нужно.
      inward.copy(dirOut).addScaledVector(dirIn, -dirIn.dot(dirOut)).normalize();
      const centre = a.clone().addScaledVector(inward, radius);
      const u = a.clone().sub(centre);
      const w = b.clone().sub(centre);
      const sinPhi = Math.max(Math.sin(phi), 1e-6);
      const arcSteps = Math.max(6, Math.ceil(phi / 0.12));

      push(a);
      cornerPoints.push(a);
      for (let s = 1; s < arcSteps; s += 1) {
        const angle = (s / arcSteps) * phi;
        push(centre.clone()
          .addScaledVector(u, Math.sin(phi - angle) / sinPhi)
          .addScaledVector(w, Math.sin(angle) / sinPhi));
      }
      cornerPoints.push(b);
      push(b);
    }
    push(pts[pts.length - 1]);

    this.dense = dense;
    const cum = [0];
    let total = 0;
    for (let i = 1; i < dense.length; i += 1) {
      total += dense[i].distanceTo(dense[i - 1]);
      cum.push(total);
    }
    this.cum = cum;
    this.length = total;

    // Муфты ставим по обе стороны отвода: на прямой, у самой касательной точки.
    // Плюс по одной на каждом конце — это фланец. Без них прямой участок
    // гладкий, и стык двух труб ничем не отмечен; на образце же каждый конец
    // заканчивается буртиком.
    // Найти индекс ближайшей точки ломаной дешевле, чем вести его через push().
    const cornerT = cornerPoints.map((point) => {
      let best = 0;
      let bestD = Infinity;
      for (let i = 0; i < dense.length; i += 1) {
        const dd = dense[i].distanceToSquared(point);
        if (dd < bestD) { bestD = dd; best = i; }
      }
      return total > 1e-9 ? cum[best] / total : 0;
    });
    this.corners = [0, ...cornerT, 1];
  }

  getLength() {
    return this.length;
  }

  getPoint(t) {
    if (this.dense.length < 2) return this.dense[0] ? this.dense[0].clone() : new THREE.Vector3();
    const target = THREE.MathUtils.clamp(t, 0, 1) * this.length;
    let lo = 0;
    let hi = this.cum.length - 1;
    while (lo + 1 < hi) {
      const mid = (lo + hi) >> 1;
      if (this.cum[mid] <= target) lo = mid; else hi = mid;
    }
    const span = this.cum[hi] - this.cum[lo];
    const f = span > 1e-12 ? (target - this.cum[lo]) / span : 0;
    return this.dense[lo].clone().lerp(this.dense[hi], f);
  }
}

// Посадка на стыке. Это три разных предмета, а не три настройки одного:
//   collar — муфта: короткое плавное утолщение, читается как сварной шов;
//   flange — фланец: плоская плита и коническая шейка, кромка плиты отвесная;
//   clamp  — хомут: узкая стальная лента, выступает мало и стоит отвесно.
// Пропорции взяты не с потолка. У настоящих фланцев диаметр плиты 1.5–1.7
// диаметра трубы, толщина плиты 0.09–0.13, длина шейки 0.14–0.18 (таблица
// PIPE из anymachine/pipework). На сетке 96³ плита толщиной 0.012 — это
// пол-ячейки, поэтому фитинг здесь толще настоящего: он обязан читаться
// формой, а не быть инженерной копией. Где предел — говорит tube-grid-note.
function tubeCollarFactor(positions, t, length, opts) {
  if (!positions || !positions.length) return 1;
  const halfWidth = Math.max(0.006, opts?.collar ?? 0.028);
  const bulge = THREE.MathUtils.clamp(opts?.bulge ?? 0.3, 0, 1.5);
  const fitting = opts?.fitting ?? 'collar';
  // Ищем ближайшую посадку, а не считаем форму для каждой: все три профиля
  // монотонно падают от центра, поэтому максимум по стыкам — это минимум по u.
  let u = Infinity;
  for (let i = 0; i < positions.length; i += 1) {
    const q = (Math.abs(t - positions[i]) * length) / halfWidth;
    if (q < u) u = q;
  }
  if (u >= 1) return 1;
  let w;
  if (fitting === 'flange') w = u <= 0.45 ? 1 : (1 - u) / 0.55;
  else if (fitting === 'clamp') w = u <= 0.75 ? 1 : (1 - u) / 0.25;
  else {
    const u2 = u * u;
    w = 1 - u2 * u2 * u2;
  }
  // Хомут — лента, а не прилив: он выступает примерно на треть от фланца.
  const scale = fitting === 'clamp' ? 0.34 : 1;
  return 1 + bulge * w * scale;
}

// Хомуты по всей длине: узкие ленты, а не только посадки на стыках. Считаются
// один раз на операцию — в горячем цикле по вокселям лишней работы нет.
function fittingPositions(corners, length, opts) {
  if (!corners || opts?.fitting !== 'clamp') return corners;
  const bands = Math.min(12, Math.round(opts.bands ?? 0));
  if (bands <= 0) return corners;
  const halfWidth = Math.max(0.006, opts.collar ?? 0.028);
  const out = corners.slice();
  for (let i = 0; i < bands; i += 1) {
    const tc = (i + 0.5) / bands;
    let onJoint = false;
    for (let j = 0; j < corners.length; j += 1) {
      if (Math.abs(tc - corners[j]) * length < halfWidth) { onJoint = true; break; }
    }
    if (!onJoint) out.push(tc);
  }
  return out;
}

function applyTube(field, op) {
  const { map, scale } = transformedPoints(op);
  const points = (op.points || []).map(map);
  const base = THREE.MathUtils.clamp((op.radius ?? 0.075) * scale, 0.012, radiusLimit(field, 1.2));
  const mode = opMode(op);
  const strength = THREE.MathUtils.clamp(op.strengthFactor ?? 1.05, 0.05, 2.4);
  const hardness = THREE.MathUtils.clamp(op.hardness ?? 0.6, 0.05, 1);
  const influence = 1.18 + 0.3 * (1 - hardness);
  const power = 1.1 + 1.9 * hardness;
  const table = profileTable(power, op.curve);
  const isoFalloff = Math.max(table[Math.min(PROFILE_LAST, ((1 / (influence * influence)) * PROFILE_LAST) | 0)], 1 / 8);
  const amplitude = (ISO / isoFalloff) * strength;
  const color = op.color ? new THREE.Color(op.color) : CLAY_COLOR;
  const profile = op.profile;
  const ribs = op.ribs;
  const flatness = THREE.MathUtils.clamp(op.flatness ?? 1, 0.3, 1);
  // pipe — прямой трубопровод с отводами; без него трубка остаётся сплайном.
  const pipe = op.pipe || null;

  if (points.length < 2) {
    if (points.length === 1) {
      stampBall(field, points[0], op.radius * scale, op.sign, op.strengthFactor ?? 1, op.hardness, op.color, mode, op.blend ?? 0, op.curve);
    }
    return;
  }

  const curve = pipe
    ? new PipePath(points, Math.max(0.001, (pipe.fillet ?? 0.05) * scale))
    : new THREE.CatmullRomCurve3(points, false, 'centripetal', 0.5);
  const length = curve.getLength();
  const collars = pipe ? fittingPositions(curve.corners, length, pipe) : null;
  // Шаг выборки задаётся только геометрией оси: радиус больше не привязан к
  // выборкам, он считается аналитически в ближайшей точке (см. проход 1).
  // Поэтому гофра не требует плотной выборки — 12 гребней на 10 выборках
  // раньше давали случайные бугры, теперь это просто 12 гребней.
  const byRadius = Math.ceil(length / Math.max(base * 0.45, 0.02));
  // Отводы надо разрешить отдельно: дуга короткая, и на шаге «по радиусу» она
  // превращается в один срез вместо скругления.
  const byCorners = collars ? Math.ceil(collars.length / 2) * 8 : 0;
  const steps = THREE.MathUtils.clamp(Math.max(byRadius, byCorners), 10, 240);
  const samples = [];
  for (let i = 0; i <= steps; i += 1) {
    const t = i / steps;
    samples.push({
      p: curve.getPoint(t),
      t,
      radius: base * tubeProfileAt(profile, t) * tubeRibFactor(ribs, t) * tubeCollarFactor(collars, t, length, pipe) * 0.5,
    });
  }

  const size = field.size;
  const data = field.field;
  const palette = field.palette;
  const size2 = size * size;
  const toGrid = (v) => ((v + 1) / 2) * size;

  const ends = op.ends || {};
  const capA = ends.a?.cap === 'flat' ? tubeEndPlane(samples, true, ends.a.angle) : null;
  const capB = ends.b?.cap === 'flat' ? tubeEndPlane(samples, false, ends.b.angle) : null;

  // Границы расчёта: по выборкам плюс максимальный радиус и запас ядра.
  // Максимум берём по всему профилю и по амплитудам гофры и муфты, а не по
  // выборкам: гребень может попасть между выборками, и тогда его срежет коробка.
  const ribDepth = ribs?.count ? THREE.MathUtils.clamp(ribs.depth ?? 0.18, 0, 0.8) : 0;
  const collarBulge = collars ? THREE.MathUtils.clamp(pipe?.bulge ?? 0.3, 0, 1.5) : 0;
  let peakProfile = 1;
  for (let i = 0; i <= 32; i += 1) peakProfile = Math.max(peakProfile, tubeProfileAt(profile, i / 32));
  const maxRadius = base * peakProfile * (1 + ribDepth) * (1 + collarBulge) * 0.5;
  const margin = maxRadius * influence + 1e-4;
  const box = new THREE.Box3();
  for (const s of samples) box.expandByPoint(s.p);
  box.expandByScalar(margin);

  const minX = Math.max(1, Math.floor(toGrid(box.min.x)));
  const maxX = Math.min(size - 2, Math.ceil(toGrid(box.max.x)));
  const minY = Math.max(1, Math.floor(toGrid(box.min.y)));
  const maxY = Math.min(size - 2, Math.ceil(toGrid(box.max.y)));
  const minZ = Math.max(1, Math.floor(toGrid(box.min.z)));
  const maxZ = Math.min(size - 2, Math.ceil(toGrid(box.max.z)));
  if (minX > maxX || minY > maxY || minZ > maxZ) return;

  const scratch = tubeScratchFor(size);
  const distBuffer = scratch.distance;
  const paramBuffer = scratch.param;
  const invSteps = 1 / steps;
  const EMPTY = 1e9;
  for (let z = minZ; z <= maxZ; z += 1) {
    for (let y = minY; y <= maxY; y += 1) {
      const row = size2 * z + size * y;
      for (let x = minX; x <= maxX; x += 1) distBuffer[row + x] = EMPTY;
    }
  }

  // Проход 1: расстояние до осевой линии — и всё.
  //
  // Здесь была ловушка. Раньше минимум брался по (расстояние − радиус), то
  // есть трубка считалась объединением капсул. Для ровного стержня это
  // незаметно, но на гофре толстое сечение в четверти периода «подтекает»
  // вбок вдоль оси и заливает соседнюю впадину: задаёшь глубину 0.35,
  // получаешь 0.12. Заметённая трубка — это не объединение капсул, а
  // «ближайшая точка оси, радиус в ней». Поэтому держим минимум расстояния
  // и запоминаем t этой точки, а радиус считаем потом.
  const segment = new THREE.Vector3();
  const rel = new THREE.Vector3();
  const perp = new THREE.Vector3();
  const axisU = new THREE.Vector3();
  const axisV = new THREE.Vector3();
  const up = new THREE.Vector3(0, 1, 0);

  for (let i = 0; i < samples.length - 1; i += 1) {
    const a = samples[i];
    const b = samples[i + 1];
    segment.subVectors(b.p, a.p);
    const segLength2 = segment.lengthSq();
    if (segLength2 < 1e-12) continue;
    // Запас коробки — по глобальному максимуму радиуса: гребень гофры может
    // попасть между выборками, и тогда тесная коробка срежет его.
    const reach = maxRadius * influence;
    // Поперечный базис сегмента: нужен для плоского сечения.
    axisU.copy(segment).normalize();
    axisV.copy(Math.abs(axisU.y) > 0.92 ? new THREE.Vector3(1, 0, 0) : up).cross(axisU).normalize();
    const axisW = new THREE.Vector3().crossVectors(axisU, axisV).normalize();

    const sMin = new THREE.Vector3(
      Math.min(a.p.x, b.p.x) - reach,
      Math.min(a.p.y, b.p.y) - reach,
      Math.min(a.p.z, b.p.z) - reach,
    );
    const sMax = new THREE.Vector3(
      Math.max(a.p.x, b.p.x) + reach,
      Math.max(a.p.y, b.p.y) + reach,
      Math.max(a.p.z, b.p.z) + reach,
    );
    const sx0 = Math.max(minX, Math.floor(toGrid(sMin.x)));
    const sx1 = Math.min(maxX, Math.ceil(toGrid(sMax.x)));
    const sy0 = Math.max(minY, Math.floor(toGrid(sMin.y)));
    const sy1 = Math.min(maxY, Math.ceil(toGrid(sMax.y)));
    const sz0 = Math.max(minZ, Math.floor(toGrid(sMin.z)));
    const sz1 = Math.min(maxZ, Math.ceil(toGrid(sMax.z)));

    for (let z = sz0; z <= sz1; z += 1) {
      const pz = (2 * z) / size - 1;
      for (let y = sy0; y <= sy1; y += 1) {
        const py = (2 * y) / size - 1;
        const row = size2 * z + size * y;
        for (let x = sx0; x <= sx1; x += 1) {
          const px = (2 * x) / size - 1;
          rel.set(px - a.p.x, py - a.p.y, pz - a.p.z);
          const along = THREE.MathUtils.clamp(rel.dot(segment) / segLength2, 0, 1);
          const cx = a.p.x + segment.x * along;
          const cy = a.p.y + segment.y * along;
          const cz = a.p.z + segment.z * along;
          const dx = px - cx;
          const dy = py - cy;
          const dz = pz - cz;
          const dist = Math.sqrt(dx * dx + dy * dy + dz * dz);
          const t = (i + along) * invSteps;
          // Плоское сечение — единственный случай, где нужен радиус уже здесь:
          // эллиптическая метрика зависит от него. Считаем по t, а не по
          // интерполяции концов, чтобы не появилось граней на стыках.
          let rank = dist;
          if (flatness < 0.999) {
            const radius = Math.max(1e-5, base * tubeProfileAt(profile, t) * tubeRibFactor(ribs, t) * tubeCollarFactor(collars, t, length, pipe) * 0.5);
            perp.set(dx, dy, dz);
            const u = perp.dot(axisV) / radius;
            const v = perp.dot(axisW) / (radius * flatness);
            rank = (Math.sqrt(u * u + v * v) - 1) * radius * flatness;
          }
          const idx = row + x;
          if (rank < distBuffer[idx]) {
            distBuffer[idx] = rank;
            paramBuffer[idx] = t;
          }
        }
      }
    }
  }

  // Проход 2: значение поля из расстояния плюс торцевые плоскости.
  const colorTable = new Float32Array(PROFILE_SAMPLES);
  for (let i = 0; i < PROFILE_SAMPLES; i += 1) {
    colorTable[i] = Math.pow(Math.min(1, (amplitude * table[i]) / ISO), 3);
  }
  const plane = new THREE.Vector3();
  for (let z = minZ; z <= maxZ; z += 1) {
    const pz = (2 * z) / size - 1;
    for (let y = minY; y <= maxY; y += 1) {
      const py = (2 * y) / size - 1;
      const row = size2 * z + size * y;
      for (let x = minX; x <= maxX; x += 1) {
        const idx = row + x;
        const rank = distBuffer[idx];
        if (rank >= EMPTY) continue;
        const px = (2 * x) / size - 1;
        // Радиус — в той же точке оси, что дала ближайшее расстояние: иначе
        // поле «прыгает» на стыке сегментов с разной толщиной.
        const t = paramBuffer[idx];
        const localRadius = Math.max(0.004, base * tubeProfileAt(profile, t) * tubeRibFactor(ribs, t) * tubeCollarFactor(collars, t, length, pipe) * 0.5);
        // Для плоского сечения rank — уже эллиптическое расстояние со знаком.
        let sd = flatness < 0.999 ? rank : rank - localRadius;
        if (capA) {
          plane.set(px - capA.point.x, py - capA.point.y, pz - capA.point.z);
          sd = Math.max(sd, plane.dot(capA.normal));
        }
        if (capB) {
          plane.set(px - capB.point.x, py - capB.point.y, pz - capB.point.z);
          sd = Math.max(sd, plane.dot(capB.normal));
        }
        const reach = localRadius * influence;
        if (reach <= 1e-5) continue;
        const d = sd + localRadius;
        const u2 = (d / reach) * (d / reach);
        if (u2 >= 1) continue;
        const ti = (u2 * PROFILE_LAST) | 0;
        const value = amplitude * table[ti];
        data[idx] = mergeValue(data[idx], value, mode, op.blend ?? 0);
        const weight = colorTable[ti];
        const p3 = idx * 3;
        palette[p3] += color.r * weight;
        palette[p3 + 1] += color.g * weight;
        palette[p3 + 2] += color.b * weight;
      }
    }
  }
}


function applyLathe(field, op) {
  const { map, scale } = transformedPoints(op);
  const profile = op.profile || [
    { y: -0.28, r: 0.16 },
    { y: -0.14, r: 0.26 },
    { y: 0.12, r: 0.26 },
    { y: 0.28, r: 0.16 },
  ];

  for (let s = 0; s < profile.length - 1; s += 1) {
    const a = profile[s];
    const b = profile[s + 1];
    const height = Math.abs(b.y - a.y);
    const rows = THREE.MathUtils.clamp(Math.ceil(height / Math.max(op.radius * scale * 0.22, 0.008)), 3, 80);

    for (let row = 0; row <= rows; row += 1) {
      const t = row / rows;
      const y = THREE.MathUtils.lerp(a.y, b.y, t);
      const r = THREE.MathUtils.lerp(a.r, b.r, t);
      if (r <= 0.0001) continue;
      const around = THREE.MathUtils.clamp(Math.ceil((2 * Math.PI * r) / Math.max(op.radius * scale * 0.18, 0.008)), 8, 180);

      for (let k = 0; k < around; k += 1) {
        const angle = (k / around) * Math.PI * 2;
        const p = map(new THREE.Vector3(Math.cos(angle) * r, y, Math.sin(angle) * r));
        stampBall(field, p, op.radius * scale, op.sign, op.strengthFactor ?? 1, op.hardness, op.color, opMode(op), op.blend ?? 0, op.curve);
      }
    }
  }
}

function applyPanel(field, op) {
  const { map, scale } = transformedPoints(op);
  const size = op.size || { w: 0.5, h: 0.32, d: 0.16 };
  const step = Math.max(op.radius * scale * 0.3, 0.012);
  const nx = Math.max(2, Math.min(24, Math.ceil(size.w / step)));
  const ny = Math.max(2, Math.min(18, Math.ceil(size.h / step)));
  const nz = Math.max(2, Math.min(10, Math.ceil(size.d / step)));

  for (let ix = 0; ix <= nx; ix += 1) {
    for (let iy = 0; iy <= ny; iy += 1) {
      for (let iz = 0; iz <= nz; iz += 1) {
        const p = map(
          new THREE.Vector3(
            THREE.MathUtils.lerp(-size.w / 2, size.w / 2, ix / nx),
            THREE.MathUtils.lerp(-size.h / 2, size.h / 2, iy / ny),
            THREE.MathUtils.lerp(-size.d / 2, size.d / 2, iz / nz),
          ),
        );
        stampBall(field, p, op.radius * scale, op.sign, (op.strengthFactor ?? 1) * 0.82, op.hardness, op.color, opMode(op), op.blend ?? 0, op.curve);
      }
    }
  }
}

function applyBox(field, op) {
  // Rounded-box kernel evaluated directly (no sphere grid): a cube brush stamp
  // used to expand into thousands of ball stamps, which made a single stroke
  // take seconds to rebuild.
  const frame = op.frame || new THREE.Matrix4();
  // Grid cells -> field-local -> stamp space. No node-space half extent here:
  // the frame already carries the brick scale, so dividing again would shrink
  // every box inside a sub-brick.
  const inverse = new THREE.Matrix4().copy(frame).invert();
  const size = op.size || { w: 0.5, h: 0.32, d: 0.16 };
  const hw = Math.max(size.w / 2, 0.004);
  const hh = Math.max(size.h / 2, 0.004);
  const hd = Math.max(size.d / 2, 0.004);
  // Фаска. Раньше `radius` у коробки молча игнорировался, и все плиты были
  // остроугольными брусками: кромка ловит свет одной точкой, и деталь читается
  // «майнкрафтом», а не металлом. Фаска — это и есть hard-surface.
  const bevel = THREE.MathUtils.clamp(op.bevel ?? 0, 0, 0.45 * Math.min(hw, hh, hd));
  // Ширина спада поля. У острой коробки она пропорциональна габариту (как было),
  // у фаски — самой фаске: маленькая фаска обязана читаться острой кромкой, а не
  // размытой. Пол 0.012 держит спад хотя бы в ячейку, иначе marching cubes
  // начинает ступенчато.
  const falloff = bevel > 1e-5 ? Math.max(bevel * 1.6, 0.012) : 0;

  const h = THREE.MathUtils.clamp(op.hardness ?? 0.6, 0.05, 1);
  const power = 1.1 + 1.9 * h;
  const influence = 1.18 + 0.3 * (1 - h);
  const isoFalloff = Math.pow(1 - 1 / (influence * influence), power);
  const amplitude = (ISO / isoFalloff) * THREE.MathUtils.clamp(op.strengthFactor ?? 1, 0.05, 2.4);
  const ballColor = op.color ? new THREE.Color(op.color) : CLAY_COLOR;
  const mode = opMode(op);
  const blend = op.blend ?? 0;

  // AABB of the oriented box, padded to the kernel reach.
  const box = new THREE.Box3();
  const reach = influence * 1.02;
  for (const sx of [-1, 1]) {
    for (const sy of [-1, 1]) {
      for (const sz of [-1, 1]) {
        box.expandByPoint(new THREE.Vector3(sx * hw * reach, sy * hh * reach, sz * hd * reach).applyMatrix4(frame));
      }
    }
  }

  const N = field.size;
  const data = field.field;
  const palette = field.palette;
  const toCell = (value) => THREE.MathUtils.clamp(Math.round(((value + 1) / 2) * N), 1, N - 2);
  const minX = toCell(box.min.x); const maxX = toCell(box.max.x);
  const minY = toCell(box.min.y); const maxY = toCell(box.max.y);
  const minZ = toCell(box.min.z); const maxZ = toCell(box.max.z);
  const point = new THREE.Vector3();
  const invReach2 = 1 / (influence * influence);
  const size2 = N * N;
  const ib = hw - bevel; const jb = hh - bevel; const kb = hd - bevel;
  // Решётка как часть коробки, а не десяток тонких брусков-вычитаний.
  // На 128³ ячейка 0.0156, поэтому ребро 0.007 физически не существует:
  // перебор из отдельных плашек давал «пустую» панель. Прорезь считается
  // прямо в ядре по локальной координате, так что её ширину можно задать
  // честными двумя-тремя ячейками, а число — одним числом `count`.
  const slots = op.slots || null;
  const slotAxis = slots ? (slots.axis === 'y' ? 1 : slots.axis === 'z' ? 2 : 0) : 0;
  const slotSpan = slots ? [size.w, size.h, size.d][slotAxis] : 0;
  const slotCount = slots ? THREE.MathUtils.clamp(Math.round(slots.count ?? 3), 1, 16) : 0;
  const slotWidth = slots ? Math.max(0.012, slots.width ?? 0.024) : 0;
  const slotDepth = slots ? THREE.MathUtils.clamp(slots.depth ?? 0.55, 0, 0.95) : 0;
  const slotPitch = slotCount ? slotSpan / slotCount : 0;
  const slotHalf = slotWidth / 2;
  // Тёмная подложка: прорезь без неё просто открывает светлый материал под
  // плитой и в кадре не читается (gibbon08). Подложка остаётся в поле чуть
  // ниже ISO — это утопление с цветом, а не сквозная дыра.
  const backingColor = slots?.backing ? new THREE.Color(slots.backing) : null;
  // Заклёпки — та же причина: отдельный шарик радиусом 0.008 на 128³ не
  // существует, а ряд из сорока операций съедает время пересборки. Ряды
  // считаются прямо в ядре плиты и добавляются к её полю максимумом.
  const studs = op.studs || null;
  const studFace = studs?.face === 'x' ? 0 : studs?.face === 'y' ? 1 : 2;
  const studSign = studs?.negative ? -1 : 1;
  const studCols = studs ? THREE.MathUtils.clamp(Math.round(studs.cols ?? 6), 1, 16) : 0;
  const studRows = studs ? THREE.MathUtils.clamp(Math.round(studs.rows ?? 5), 1, 16) : 0;
  const studRadius = studs ? Math.max(0.008, studs.radius ?? 0.012) : 0;
  const studLimitU = studFace === 0 ? hh : hw;
  const studLimitV = studFace === 2 ? hh : hd;
  const studInset = Math.min(studRadius * 1.25, Math.min(studLimitU, studLimitV) * 0.4);
  const studStepU = studCols > 1 ? (2 * (studLimitU - studInset)) / (studCols - 1) : 0;
  const studStepV = studRows > 1 ? (2 * (studLimitV - studInset)) / (studRows - 1) : 0;
  const studFalloff = Math.max(studRadius * 0.38, 0.008);
  const studAmplitude = (ISO / isoFalloff) * 0.9;
  const studColor = studs?.color ? new THREE.Color(studs.color) : null;

  for (let z = minZ; z <= maxZ; z += 1) {
    for (let y = minY; y <= maxY; y += 1) {
      for (let x = minX; x <= maxX; x += 1) {
        point.set((2 * x) / N - 1, (2 * y) / N - 1, (2 * z) / N - 1).applyMatrix4(inverse);
        let q;
        if (bevel > 1e-5) {
          // Точное расстояние до скруглённой коробки: снаружи — до кромки,
          // внутри — до ближайшей грани. q = 1 ровно на поверхности.
          const dx = Math.abs(point.x) - ib;
          const dy = Math.abs(point.y) - jb;
          const dz = Math.abs(point.z) - kb;
          const ox = dx > 0 ? dx : 0;
          const oy = dy > 0 ? dy : 0;
          const oz = dz > 0 ? dz : 0;
          const outside = Math.sqrt(ox * ox + oy * oy + oz * oz);
          const inside = Math.min(Math.max(dx, Math.max(dy, dz)), 0);
          const sd = outside + inside - bevel;
          // Внутри q = 0: тело сплошное, иначе вычитание прорезало бы только
          // оболочку, а глубина осталась бы на месте.
          q = sd <= 0 ? 0 : 1 + sd / falloff;
        } else {
          q = Math.max(Math.abs(point.x) / hw, Math.abs(point.y) / hh, Math.abs(point.z) / hd);
        }
        const d2 = q * q * invReach2;
        // Заклёпки живут снаружи грани, поэтому «пустые» ячейки коробки
        // нельзя отбрасывать до их расчёта — иначе бугор некуда прицепить.
        let value = d2 < 1 ? amplitude * Math.pow(1 - d2, power) : 0;
        let cellColor = ballColor;
        if (slotCount) {
          const coord = slotAxis === 1 ? point.y : slotAxis === 2 ? point.z : point.x;
          const phase = ((coord + slotSpan / 2) % slotPitch + slotPitch) % slotPitch;
          const dist = Math.abs(phase - slotPitch / 2);
          if (dist < slotHalf) {
            // Поле амплитудное: внутри значения в десятки раз выше ISO, и
            // умножение на 0.3 почти не сдвигает поверхность — прорезь
            // исчезает. Ограничиваем значение ПОРОГОМ ниже ISO: тогда в полосе
            // получается настоящий сквозной проём, а мягкий k даёт фаску кромки.
            const k = 1 - dist / slotHalf;
            const cap = ISO * (1 - slotDepth * k * k * (3 - 2 * k));
            value = Math.min(value, cap);
            if (backingColor) cellColor = backingColor;
          }
        }
        if (studCols) {
          const coord = studFace === 0 ? point.x : studFace === 1 ? point.y : point.z;
          const u = studFace === 0 ? point.y : point.x;
          const v = studFace === 2 ? point.y : point.z;
          const iu = studCols > 1
            ? THREE.MathUtils.clamp(Math.round((u + studLimitU - studInset) / studStepU), 0, studCols - 1) : 0;
          const iv = studRows > 1
            ? THREE.MathUtils.clamp(Math.round((v + studLimitV - studInset) / studStepV), 0, studRows - 1) : 0;
          const cu = studStepU ? -studLimitU + studInset + iu * studStepU : 0;
          const cv = studStepV ? -studLimitV + studInset + iv * studStepV : 0;
          const face = studSign * (studFace === 0 ? hw : studFace === 1 ? hh : hd);
          const sd = Math.hypot(u - cu, v - cv, coord - face) - studRadius;
          if (sd < 0) {
            // Внутри шарика q = 0, иначе квадрат отрицательного q даёт
            // отрицательную скобку и degree гасит бугор в ноль.
            const q = 0;
            const bump = studAmplitude * Math.pow(Math.max(0, 1 - (q * q) * invReach2), power);
            value = Math.max(value, bump);
            if (studColor) cellColor = studColor;
          }
        }
        if (value <= 0) continue;
        const idx = x + N * y + size2 * z;
        data[idx] = mergeValue(data[idx], value, mode, blend);
        // Cube the weight so the colour stays a patch at the surface instead of
        // bleeding through the whole kernel footprint.
        // У подложки вес линейный: утопление лежит ниже ISO, и кубический
        // вес сделал бы тёмную полосу почти бесцветной.
        const norm = Math.min(1, value / ISO);
        const tinted = (backingColor && cellColor === backingColor)
          || (studColor && cellColor === studColor);
        const weight = tinted ? norm : norm * norm * norm;
        const p3 = idx * 3;
        palette[p3] += cellColor.r * weight;
        palette[p3 + 1] += cellColor.g * weight;
        palette[p3 + 2] += cellColor.b * weight;
      }
    }
  }
}

// Диск/цилиндр — тело вращения с плоскими торцами, прямым ядром.
//
// Здесь была настоящая дыра в пакете. Цилиндра не было, и стыки собирались
// через `lathe`, а `applyLathe` штампует шарики только ПО КОНТУРУ профиля.
// Прямая образующая давала полую скорлупу — на экране это кольцо с дырой
// вместо ступицы, и никакая настройка профиля этого не лечила.
//
// Метрика та же, что у `applyBox`: q — нормированное расстояние, поверхность
// ровно на q = 1. Разница только в том, что по X/Z берётся радиус, а не
// полуширина. Кромка скругляется сглаженным максимумом, поэтому `bevel`
// управляет фаской, а не «мягкостью» всей детали.
function applyDisc(field, op) {
  const frame = op.frame || new THREE.Matrix4();
  const inverse = new THREE.Matrix4().copy(frame).invert();
  const radius = Math.max(op.radius ?? 0.1, 0.004);
  const halfHeight = Math.max((op.height ?? 0.2) / 2, 0.004);
  // Фаска — в единицах узла, как у коробки: два разных смысла одного поля
  // («доля» у цилиндра и «толщина» у коробки») — это гарантированная путаница
  // в панели, где ползунок один.
  const minHalf = Math.min(radius, halfHeight);
  const bevelAbs = THREE.MathUtils.clamp(op.bevel ?? 0.02, 0, 0.45 * minHalf);
  // Внутреннее тело, уменьшенное на фаску: поверхность фаски — это его
  // эквидистанта. Та же формула, что у коробки, иначе одна и та же фаска
  // читалась бы у плиты и у ступицы по-разному.
  const innerRadius = radius - bevelAbs;
  const innerHalf = halfHeight - bevelAbs;
  const falloff = bevelAbs > 1e-5 ? Math.max(bevelAbs * 1.6, 0.012) : 0;

  const h = THREE.MathUtils.clamp(op.hardness ?? 0.6, 0.05, 1);
  const power = 1.1 + 1.9 * h;
  const influence = 1.18 + 0.3 * (1 - h);
  const isoFalloff = Math.pow(1 - 1 / (influence * influence), power);
  const amplitude = (ISO / isoFalloff) * THREE.MathUtils.clamp(op.strengthFactor ?? 1, 0.05, 2.4);
  const ballColor = op.color ? new THREE.Color(op.color) : CLAY_COLOR;
  const mode = opMode(op);
  const blend = op.blend ?? 0;

  // AABB повёрнутого цилиндра: восемь углов габарита плюс запас ядра.
  const reach = influence * 1.02;
  const box = new THREE.Box3();
  for (const sx of [-1, 1]) {
    for (const sy of [-1, 1]) {
      for (const sz of [-1, 1]) {
        box.expandByPoint(new THREE.Vector3(sx * radius * reach, sy * halfHeight * reach, sz * radius * reach).applyMatrix4(frame));
      }
    }
  }

  const N = field.size;
  const data = field.field;
  const palette = field.palette;
  const toCell = (value) => THREE.MathUtils.clamp(Math.round(((value + 1) / 2) * N), 1, N - 2);
  const minX = toCell(box.min.x); const maxX = toCell(box.max.x);
  const minY = toCell(box.min.y); const maxY = toCell(box.max.y);
  const minZ = toCell(box.min.z); const maxZ = toCell(box.max.z);
  const point = new THREE.Vector3();
  const invReach2 = 1 / (influence * influence);
  const size2 = N * N;

  for (let z = minZ; z <= maxZ; z += 1) {
    for (let y = minY; y <= maxY; y += 1) {
      for (let x = minX; x <= maxX; x += 1) {
        point.set((2 * x) / N - 1, (2 * y) / N - 1, (2 * z) / N - 1).applyMatrix4(inverse);
        const a = Math.hypot(point.x, point.z);
        let q;
        if (bevelAbs > 1e-5) {
          const dr = a - innerRadius;
          const dy = Math.abs(point.y) - innerHalf;
          const ox = dr > 0 ? dr : 0;
          const oy = dy > 0 ? dy : 0;
          const outside = Math.sqrt(ox * ox + oy * oy);
          const inside = Math.min(Math.max(dr, dy), 0);
          const sd = outside + inside - bevelAbs;
          q = sd <= 0 ? 0 : 1 + sd / falloff;
        } else {
          q = Math.max(a / radius, Math.abs(point.y) / halfHeight);
        }
        const d2 = q * q * invReach2;
        if (d2 >= 1) continue;
        const value = amplitude * Math.pow(1 - d2, power);
        const idx = x + N * y + size2 * z;
        data[idx] = mergeValue(data[idx], value, mode, blend);
        const weight = Math.pow(Math.min(1, value / ISO), 3);
        const p3 = idx * 3;
        palette[p3] += ballColor.r * weight;
        palette[p3 + 1] += ballColor.g * weight;
        palette[p3 + 2] += ballColor.b * weight;
      }
    }
  }
}

function applyTorus(field, op) {
  const { map, scale } = transformedPoints(op);
  const major = (op.majorRadius || 0.18) * scale;
  const minor = (op.minorRadius || op.radius) * scale;
  const around = THREE.MathUtils.clamp(Math.ceil((2 * Math.PI * major) / Math.max(minor * 0.18, 0.008)), 12, 180);
  for (let i = 0; i < around; i += 1) {
    const angle = (i / around) * Math.PI * 2;
    const p = map(new THREE.Vector3(Math.cos(angle) * major, 0, Math.sin(angle) * major));
    stampBall(field, p, minor, op.sign, op.strengthFactor ?? 1, op.hardness, op.color, opMode(op), op.blend ?? 0, op.curve);
  }
}

function applySmooth(field, op) {
  const { map, scale } = transformedPoints(op);
  const center = map(op.center || new THREE.Vector3());
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.85));
  const strength = THREE.MathUtils.clamp(op.strengthFactor ?? 0.75, 0, 1);
  const size = field.size;
  const source = Float32Array.from(field.field);
  const sourcePalette = Float32Array.from(field.palette);

  const cx = ((center.x + 1) / 2) * size;
  const cy = ((center.y + 1) / 2) * size;
  const cz = ((center.z + 1) / 2) * size;
  const rGrid = (radius / 2) * size;

  const x0 = Math.max(2, Math.floor(cx - rGrid));
  const x1 = Math.min(size - 3, Math.ceil(cx + rGrid));
  const y0 = Math.max(2, Math.floor(cy - rGrid));
  const y1 = Math.min(size - 3, Math.ceil(cy + rGrid));
  const z0 = Math.max(2, Math.floor(cz - rGrid));
  const z1 = Math.min(size - 3, Math.ceil(cz + rGrid));

  for (let z = z0; z <= z1; z += 1) {
    for (let y = y0; y <= y1; y += 1) {
      for (let x = x0; x <= x1; x += 1) {
        const dx = x - cx;
        const dy = y - cy;
        const dz = z - cz;
        const dist = Math.sqrt(dx * dx + dy * dy + dz * dz) / Math.max(rGrid, 0.0001);
        if (dist > 1) continue;

        const idx = x + size * y + size * size * z;
        let sum = 0;
        let count = 0;
        for (let oz = -1; oz <= 1; oz += 1) {
          for (let oy = -1; oy <= 1; oy += 1) {
            for (let ox = -1; ox <= 1; ox += 1) {
              sum += source[idx + ox + size * oy + size * size * oz];
              count += 1;
            }
          }
        }
        const falloff = 1 - dist * dist;
        field.field[idx] = THREE.MathUtils.lerp(source[idx], sum / count, strength * falloff);

        const p = idx * 3;
        if (sourcePalette[p] || sourcePalette[p + 1] || sourcePalette[p + 2]) {
          let cr = 0;
          let cg = 0;
          let cb = 0;
          for (let oz = -1; oz <= 1; oz += 1) {
            for (let oy = -1; oy <= 1; oy += 1) {
              for (let ox = -1; ox <= 1; ox += 1) {
                const n = (idx + ox + size * oy + size * size * oz) * 3;
                cr += sourcePalette[n];
                cg += sourcePalette[n + 1];
                cb += sourcePalette[n + 2];
              }
            }
          }
          const blend = strength * falloff;
          field.palette[p] = THREE.MathUtils.lerp(sourcePalette[p], cr / count, blend);
          field.palette[p + 1] = THREE.MathUtils.lerp(sourcePalette[p + 1], cg / count, blend);
          field.palette[p + 2] = THREE.MathUtils.lerp(sourcePalette[p + 2], cb / count, blend);
        }
      }
    }
  }
}

function applyInflate(field, op) {
  const { map, scale } = transformedPoints(op);
  const center = map(op.center || new THREE.Vector3());
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.85));
  const amount = (op.strengthFactor ?? 0.6) * 55 * (op.sign ?? 1);
  const size = field.size;

  const cx = ((center.x + 1) / 2) * size;
  const cy = ((center.y + 1) / 2) * size;
  const cz = ((center.z + 1) / 2) * size;
  const rGrid = (radius / 2) * size;

  const x0 = Math.max(1, Math.floor(cx - rGrid));
  const x1 = Math.min(size - 2, Math.ceil(cx + rGrid));
  const y0 = Math.max(1, Math.floor(cy - rGrid));
  const y1 = Math.min(size - 2, Math.ceil(cy + rGrid));
  const z0 = Math.max(1, Math.floor(cz - rGrid));
  const z1 = Math.min(size - 2, Math.ceil(cz + rGrid));

  for (let z = z0; z <= z1; z += 1) {
    for (let y = y0; y <= y1; y += 1) {
      for (let x = x0; x <= x1; x += 1) {
        const dx = x - cx;
        const dy = y - cy;
        const dz = z - cz;
        const dist = Math.sqrt(dx * dx + dy * dy + dz * dz) / Math.max(rGrid, 0.0001);
        if (dist > 1) continue;

        const idx = x + size * y + size * size * z;
        const nearSurface = Math.abs(field.field[idx] - ISO) < 70;
        if (!nearSurface) continue;
        field.field[idx] += amount * (1 - dist) * (1 - dist);
      }
    }
  }
}

// Flatten, after Medium's "sanding disk": a flat disk pressed onto the clay
// along the surface normal. Material below the disk plane is pulled up to it,
// material above is shaved off — both within the disk footprint, and both
// lerped by the lateral falloff so the rim does not cut a crater.
//
// In an amplitude field this is max() below the plane and min() above it. The
// level is calibrated so the iso surface lands on the plane itself: at f = 1 the
// target at d = 0 is a hair above ISO, so material exists just under the disk
// and stops just above it. Scaling the level by f instead would have dropped it
// under ISO at the rim and the disk would have ironed nothing.
function applyFlatten(field, op) {
  const frame = op.frame || new THREE.Matrix4();
  const scale = matrixScale(frame);
  const origin = new THREE.Vector3().applyMatrix4(frame);
  const axis = new THREE.Vector3(0, 0, 1).transformDirection(frame).normalize();
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.85));
  const hardness = THREE.MathUtils.clamp(op.hardness ?? 0.6, 0.05, 1);
  // Толщина стружки: жёсткий диск снимает тонкий слой, мягкий — плавный скос
  // шириной в половину радиуса.
  const thickness = Math.max(radius * 0.04, (op.thickness ?? radius * 0.4) * scale);
  // Уровень чуть выше ISO: поверхность ложится на плоскость с точностью до
  // двух сотых толщины, а не висит над ней. Силы у диска нет — как и в Medium,
  // где у Flatten только размер, жёсткость и привязки.
  const level = ISO * 1.02;

  const size = field.size;
  const data = field.field;
  // Жёсткость — это ширина фаски у края диска, как в Medium: жёсткий диск
  // оставляет ступеньку, мягкий — скос. Профиль кисти здесь не годится: он
  // гасит силу по всему радиусу, и срез не доходит до плоскости.
  const bevel = Math.max(0.02, 1 - hardness);

  const rGrid = (radius / 2) * size;
  const tGrid = (thickness / 2) * size;
  const ext = rGrid + tGrid;
  const cx = ((origin.x + 1) / 2) * size;
  const cy = ((origin.y + 1) / 2) * size;
  const cz = ((origin.z + 1) / 2) * size;
  const x0 = Math.max(1, Math.floor(cx - ext));
  const x1 = Math.min(size - 2, Math.ceil(cx + ext));
  const y0 = Math.max(1, Math.floor(cy - ext));
  const y1 = Math.min(size - 2, Math.ceil(cy + ext));
  const z0 = Math.max(1, Math.floor(cz - ext));
  const z1 = Math.min(size - 2, Math.ceil(cz + ext));
  const invRadius = 1 / Math.max(radius, 1e-4);
  const invThickness = 1 / Math.max(thickness, 1e-4);
  const size2 = size * size;

  for (let z = z0; z <= z1; z += 1) {
    const pz = ((2 * z) / size - 1) - origin.z;
    for (let y = y0; y <= y1; y += 1) {
      const py = ((2 * y) / size - 1) - origin.y;
      const rowOffset = size2 * z + size * y;
      for (let x = x0; x <= x1; x += 1) {
        const px = ((2 * x) / size - 1) - origin.x;
        const d = px * axis.x + py * axis.y + pz * axis.z;
        if (d > thickness || d < -thickness) continue;
        // Ось диска — это lat = 0, то есть полная сила, а не пропуск ячейки.
        const lat2 = px * px + py * py + pz * pz - d * d;
        const lat = Math.sqrt(Math.max(0, lat2)) * invRadius;
        if (lat >= 1) continue;

        const edge = THREE.MathUtils.clamp((1 - lat) / bevel, 0, 1);
        const blend = edge * edge * (3 - 2 * edge);
        if (blend <= 0.002) continue;
        // Уровень падает с высотой над плоскостью и растёт под ней.
        const target = level * (1 - d * invThickness);
        const idx = rowOffset + x;
        const current = data[idx];
        const goal = d >= 0
          ? Math.min(current, target)   // выше плоскости — снять
          : Math.max(current, target);  // ниже плоскости — добрать
        data[idx] = current + (goal - current) * blend;
      }
    }
  }
}


// inverse maps — "which source cell ends up here" — so every deformed cell needs
// a sample from between grid points.
// Trilinear read of a scalar grid at fractional cell coordinates. Deformers are
// inverse maps — "which source cell ends up here" — so every deformed cell needs
// a sample from between grid points.
function sampleGrid(data, size, x, y, z) {
  const cx = THREE.MathUtils.clamp(x, 1, size - 2.001);
  const cy = THREE.MathUtils.clamp(y, 1, size - 2.001);
  const cz = THREE.MathUtils.clamp(z, 1, size - 2.001);
  const x0 = Math.floor(cx);
  const y0 = Math.floor(cy);
  const z0 = Math.floor(cz);
  const fx = cx - x0;
  const fy = cy - y0;
  const fz = cz - z0;
  const row = size * size;
  const i000 = x0 + size * y0 + row * z0;
  const i100 = i000 + 1;
  const i010 = i000 + size;
  const i110 = i010 + 1;
  const i001 = i000 + row;
  const i101 = i001 + 1;
  const i011 = i001 + size;
  const i111 = i011 + 1;
  const c00 = data[i000] * (1 - fx) + data[i100] * fx;
  const c10 = data[i010] * (1 - fx) + data[i110] * fx;
  const c01 = data[i001] * (1 - fx) + data[i101] * fx;
  const c11 = data[i011] * (1 - fx) + data[i111] * fx;
  const c0 = c00 * (1 - fy) + c10 * fy;
  const c1 = c01 * (1 - fy) + c11 * fy;
  return c0 * (1 - fz) + c1 * fz;
}

function samplePalette(palette, size, x, y, z, out) {
  const cx = THREE.MathUtils.clamp(x, 1, size - 2.001);
  const cy = THREE.MathUtils.clamp(y, 1, size - 2.001);
  const cz = THREE.MathUtils.clamp(z, 1, size - 2.001);
  const x0 = Math.floor(cx);
  const y0 = Math.floor(cy);
  const z0 = Math.floor(cz);
  const fx = cx - x0;
  const fy = cy - y0;
  const fz = cz - z0;
  const row = size * size;
  let r = 0;
  let g = 0;
  let b = 0;
  for (let k = 0; k < 8; k += 1) {
    const dx = k & 1;
    const dy = (k >> 1) & 1;
    const dz = (k >> 2) & 1;
    const w = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy) * (dz ? fz : 1 - fz);
    const i = (x0 + dx) + size * (y0 + dy) + row * (z0 + dz);
    const p = i * 3;
    r += palette[p] * w;
    g += palette[p + 1] * w;
    b += palette[p + 2] * w;
  }
  out[0] = r;
  out[1] = g;
  out[2] = b;
}

// Warp / Elastic, after Modeler: the brush region is resampled through an
// inverse displacement, so clay is dragged, twisted or squeezed instead of
// added. This is the one thing boolean primitives cannot do — change a finished
// shape without rebuilding it.
function applyWarp(field, op) {
  const size = field.size;
  const data = field.field;
  const palette = field.palette;
  const source = Float32Array.from(data);
  const sourcePalette = Float32Array.from(palette);
  const { map, scale } = transformedPoints(op);
  const center = map(op.center || new THREE.Vector3());
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.02, radiusLimit(field, 1.0));
  const strength = THREE.MathUtils.clamp(op.strengthFactor ?? 1, 0, 2);
  const curve = op.curve || 'smooth';
  const delta = op.delta || new THREE.Vector3();
  const twist = op.twist || 0;
  const squeeze = op.scale || 0;
  const compress = op.elastic ? THREE.MathUtils.clamp(op.compressibility ?? 0.5, 0, 1) : 0;
  const axis = (op.axis ? op.axis.clone() : new THREE.Vector3(0, 1, 0)).normalize();

  const cx = ((center.x + 1) / 2) * size;
  const cy = ((center.y + 1) / 2) * size;
  const cz = ((center.z + 1) / 2) * size;
  const rGrid = (radius / 2) * size;
  if (rGrid < 0.9) return;
  const perLocal = size / 2;
  const dxg = delta.x * scale * perLocal;
  const dyg = delta.y * scale * perLocal;
  const dzg = delta.z * scale * perLocal;
  const dragLength = delta.length() / Math.max(op.radius, 0.001);

  const x0 = Math.max(1, Math.floor(cx - rGrid));
  const x1 = Math.min(size - 2, Math.ceil(cx + rGrid));
  const y0 = Math.max(1, Math.floor(cy - rGrid));
  const y1 = Math.min(size - 2, Math.ceil(cy + rGrid));
  const z0 = Math.max(1, Math.floor(cz - rGrid));
  const z1 = Math.min(size - 2, Math.ceil(cz + rGrid));
  const invR = 1 / Math.max(rGrid, 0.0001);
  const quat = new THREE.Quaternion();
  const vec = new THREE.Vector3();
  const rgb = [0, 0, 0];

  for (let z = z0; z <= z1; z += 1) {
    for (let y = y0; y <= y1; y += 1) {
      for (let x = x0; x <= x1; x += 1) {
        const rx = (x - cx) * invR;
        const ry = (y - cy) * invR;
        const rz = (z - cz) * invR;
        const dist = Math.sqrt(rx * rx + ry * ry + rz * rz);
        if (dist >= 1) continue;
        const w = falloffCurve(dist, curve) * strength;
        if (w <= 0) continue;

        let sx = x - dxg * w;
        let sy = y - dyg * w;
        let sz = z - dzg * w;

        if (twist) {
          quat.setFromAxisAngle(axis, -twist * w);
          vec.set(sx - cx, sy - cy, sz - cz).applyQuaternion(quat);
          sx = cx + vec.x;
          sy = cy + vec.y;
          sz = cz + vec.z;
        }
        if (squeeze) {
          const k = 1 / (1 + squeeze * w);
          sx = cx + (sx - cx) * k;
          sy = cy + (sy - cy) * k;
          sz = cz + (sz - cz) * k;
        }
        if (compress > 0) {
          // Elastic: pulling out thins the base, as if the clay kept its volume.
          const len = Math.max(dist, 0.0001);
          const k = compress * w * (1 - w) * Math.min(1, dragLength) * rGrid * 0.6;
          sx -= (rx / len) * k;
          sy -= (ry / len) * k;
          sz -= (rz / len) * k;
        }

        const idx = x + size * y + size * size * z;
        data[idx] = sampleGrid(source, size, sx, sy, sz);
        samplePalette(sourcePalette, size, sx, sy, sz, rgb);
        const p = idx * 3;
        palette[p] = rgb[0];
        palette[p + 1] = rgb[1];
        palette[p + 2] = rgb[2];
      }
    }
  }
}

// Buildup, after Modeler's surfacing group: clay is layered outward along the
// existing surface instead of being dropped as a ball. Successive passes grow a
// form, which is how large masses are built in the tutorials.
function applyBuildup(field, op) {
  const { map, scale } = transformedPoints(op);
  const center = map(op.center || new THREE.Vector3());
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.85));
  const amount = (op.strengthFactor ?? 0.6) * 46 * (op.sign ?? 1);
  const curve = op.curve || 'smooth';
  const colorIntensity = THREE.MathUtils.clamp(op.colorIntensity ?? 1, 0, 1);
  const color = op.color ? new THREE.Color(op.color) : null;
  const size = field.size;

  const cx = ((center.x + 1) / 2) * size;
  const cy = ((center.y + 1) / 2) * size;
  const cz = ((center.z + 1) / 2) * size;
  const rGrid = (radius / 2) * size;
  if (rGrid < 0.9) return;

  const x0 = Math.max(1, Math.floor(cx - rGrid));
  const x1 = Math.min(size - 2, Math.ceil(cx + rGrid));
  const y0 = Math.max(1, Math.floor(cy - rGrid));
  const y1 = Math.min(size - 2, Math.ceil(cy + rGrid));
  const z0 = Math.max(1, Math.floor(cz - rGrid));
  const z1 = Math.min(size - 2, Math.ceil(cz + rGrid));
  const invR = 1 / Math.max(rGrid, 0.0001);

  for (let z = z0; z <= z1; z += 1) {
    for (let y = y0; y <= y1; y += 1) {
      for (let x = x0; x <= x1; x += 1) {
        const rx = (x - cx) * invR;
        const ry = (y - cy) * invR;
        const rz = (z - cz) * invR;
        const dist = Math.sqrt(rx * rx + ry * ry + rz * rz);
        if (dist >= 1) continue;
        const idx = x + size * y + size * size * z;
        // Only the shell reacts: a buildup is a surface operation, not a blob.
        const band = 1 - Math.min(1, Math.abs(field.field[idx] - ISO) / 55);
        if (band <= 0) continue;
        const w = falloffCurve(dist, curve) * band;
        field.field[idx] += amount * w;
        if (color && colorIntensity > 0) {
          const p = idx * 3;
          const weight = w * colorIntensity;
          field.palette[p] += color.r * weight;
          field.palette[p + 1] += color.g * weight;
          field.palette[p + 2] += color.b * weight;
        }
      }
    }
  }
}

// Paint, after Modeler: colour only, geometry untouched. The weight peaks at the
// iso surface, so paint sits on the skin and does not soak the whole kernel.
function applyPaint(field, op) {
  const { map, scale } = transformedPoints(op);
  const center = map(op.center || new THREE.Vector3());
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.85));
  const curve = op.curve || 'smooth';
  const rate = THREE.MathUtils.clamp(op.rate ?? 0.5, 0.02, 1);
  const color = new THREE.Color(op.color || '#ffffff');
  const size = field.size;

  const cx = ((center.x + 1) / 2) * size;
  const cy = ((center.y + 1) / 2) * size;
  const cz = ((center.z + 1) / 2) * size;
  const rGrid = (radius / 2) * size;
  if (rGrid < 0.9) return;

  const x0 = Math.max(1, Math.floor(cx - rGrid));
  const x1 = Math.min(size - 2, Math.ceil(cx + rGrid));
  const y0 = Math.max(1, Math.floor(cy - rGrid));
  const y1 = Math.min(size - 2, Math.ceil(cy + rGrid));
  const z0 = Math.max(1, Math.floor(cz - rGrid));
  const z1 = Math.min(size - 2, Math.ceil(cz + rGrid));
  const invR = 1 / Math.max(rGrid, 0.0001);

  for (let z = z0; z <= z1; z += 1) {
    for (let y = y0; y <= y1; y += 1) {
      for (let x = x0; x <= x1; x += 1) {
        const rx = (x - cx) * invR;
        const ry = (y - cy) * invR;
        const rz = (z - cz) * invR;
        const dist = Math.sqrt(rx * rx + ry * ry + rz * rz);
        if (dist >= 1) continue;
        const idx = x + size * y + size * size * z;
        const band = 1 - Math.min(1, Math.abs(field.field[idx] - ISO) / 34);
        if (band <= 0) continue;
        const weight = falloffCurve(dist, curve) * band * rate * 2.5;
        const p = idx * 3;
        field.palette[p] += color.r * weight;
        field.palette[p + 1] += color.g * weight;
        field.palette[p + 2] += color.b * weight;
      }
    }
  }
}

// Capsule / Cylinder / Gouge brushes: a chain of spheres along the brush axis.
// Modeler builds these from swept profiles; a chain with the right spacing is
// the same shape in an SDF and costs nothing extra.
function applySwept(field, op) {
  const { map, scale } = transformedPoints(op);
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.6));
  const height = THREE.MathUtils.clamp(op.height ?? radius * 1.6, 0.01, 1.6) * scale;
  const taper = THREE.MathUtils.clamp(op.taper ?? 0, 0, 1);
  const mode = opMode(op);
  const steps = THREE.MathUtils.clamp(Math.ceil(height / Math.max(radius * 0.28, 0.01)), 2, 26);
  for (let i = 0; i <= steps; i += 1) {
    const t = i / steps;
    const y = (t - 0.5) * height;
    const r = radius * THREE.MathUtils.lerp(1, Math.max(0.12, 1 - taper), t);
    stampBall(
      field,
      map(new THREE.Vector3(0, y, 0)),
      r,
      op.sign,
      op.strengthFactor ?? 1,
      op.hardness,
      op.color,
      mode,
      op.blend ?? 0,
      op.curve,
    );
  }
}

function applyGouge(field, op) {
  const { map, scale } = transformedPoints(op);
  const radius = THREE.MathUtils.clamp(op.radius * scale, 0.01, radiusLimit(field, 0.6));
  const height = THREE.MathUtils.clamp(op.height ?? radius * 2.2, 0.01, 1.6) * scale;
  const steps = THREE.MathUtils.clamp(Math.ceil(height / Math.max(radius * 0.3, 0.01)), 2, 22);
  for (let i = 0; i <= steps; i += 1) {
    const t = i / steps;
    const y = (t - 0.5) * height;
    // Cone tapering to a point: the gouge cuts channels, not round pits.
    const r = radius * THREE.MathUtils.lerp(1, 0.08, t);
    stampBall(
      field,
      map(new THREE.Vector3(0, y, 0)),
      r,
      op.sign,
      op.strengthFactor ?? 1,
      Math.max(op.hardness ?? 0.8, 0.7),
      op.color,
      opMode(op),
      op.blend ?? 0,
      op.curve,
    );
  }
}

// Vertex colors accumulate per stamp, so overlapping strokes would clip to
// white. Normalizing by the dominant channel keeps the brush hue instead.
// Отдельной функцией, потому что дописывание штампа в готовый буфер (см.
// sparse-field.js) не делает seal, но нормализацию палитры делать обязано:
// иначе на штрихе цвет уезжает в белое.
export function normalizePalette(field) {
  const palette = field.palette;
  for (let i = 0; i < palette.length; i += 3) {
    const max = Math.max(palette[i], palette[i + 1], palette[i + 2]);
    if (max > 1) {
      palette[i] /= max;
      palette[i + 1] /= max;
      palette[i + 2] /= max;
    }
  }
}

export function finalizeField(field) {
  sealField(field);
  normalizePalette(field);
}

// Marching cubes never polygonises the outermost cell layer of its grid, so any
// isosurface that reaches the edge is cut open — a flat, sharp-rimmed hole.
// Fading the field to zero before the edge turns that cut into a closed surface
// instead, no matter where a stamp was placed. Cost is one pass over the grid,
// and only the outer shell is touched.
const SEAL_INNER = 0.88;
const SEAL_OUTER = 0.975;

export function sealField(field) {  const N = field.size;
  const data = field.field;
  // The isosurface only depends on where the field crosses ISO, so capping the
  // amplitude changes nothing visually — but it lets the edge window pull the
  // field below ISO within a couple of cells instead of overshooting 40x.
  const ceiling = ISO * 1.25;
  for (let i = 0; i < data.length; i += 1) {
    if (data[i] > ceiling) data[i] = ceiling;
  }
  const span = SEAL_OUTER - SEAL_INNER;
  const window = new Float32Array(N);
  for (let i = 0; i < N; i += 1) {
    const t = Math.abs((2 * i) / N - 1);
    const s = THREE.MathUtils.clamp((t - SEAL_INNER) / span, 0, 1);
    window[i] = 1 - s * s * (3 - 2 * s);
  }
  const row = N * N;
  for (let z = 0; z < N; z += 1) {
    const wz = window[z];
    for (let y = 0; y < N; y += 1) {
      const wzy = Math.min(wz, window[y]);
      const base = row * z + N * y;
      if (wzy <= 0) {
        for (let x = 0; x < N; x += 1) data[base + x] = 0;
        continue;
      }
      if (wzy >= 1) {
        // Interior row: only the x window can still bite.
        let x = 0;
        while (x < N && window[x] >= 1) x += 1;
        for (; x < N; x += 1) {
          if (window[x] >= 1) continue;
          data[base + x] *= window[x];
        }
        continue;
      }
      for (let x = 0; x < N; x += 1) data[base + x] *= Math.min(wzy, window[x]);
    }
  }
}

export function applyOperation(field, op) {
  switch (op.type) {
    case 'blob':
      applyBlob(field, op);
      break;
    case 'tube':
      applyTube(field, op);
      break;
    case 'lathe':
      applyLathe(field, op);
      break;
    case 'panel':
      applyPanel(field, op);
      break;
    case 'box':
      applyBox(field, op);
      break;
    case 'disc':
      applyDisc(field, op);
      break;
    case 'torus':
      applyTorus(field, op);
      break;
    case 'smooth':
      applySmooth(field, op);
      break;
    case 'inflate':
      applyInflate(field, op);
      break;
    case 'flatten':
      applyFlatten(field, op);
      break;
    case 'warp':
      applyWarp(field, op);
      break;
    case 'buildup':
      applyBuildup(field, op);
      break;
    case 'paint':
      applyPaint(field, op);
      break;
    case 'capsule':
    case 'cylinder':
      applySwept(field, op);
      break;
    case 'gouge':
      applyGouge(field, op);
      break;
    default:
      console.warn('Unknown clay operation', op.type);
  }
}

// Applies the stack in order. Intersecting with empty space would erase the
// whole node, so the first primitive in a chain defines the base: an intersect
// at the start behaves like a union. Same rule as Modeler's primitive containers.
// Exported because the sparse brick builder applies ops itself and used to skip
// this rule, which made the first operand's mode silently ignored.
export function applyOps(field, ops, transform = null) {
  let hasContent = false;
  for (const op of ops) {
    const prepared = transform ? transform(op) : op;
    const mode = opMode(prepared);
    if (mode === 'intersect' && !hasContent) applyOperation(field, { ...prepared, mode: 'union' });
    else applyOperation(field, prepared);
    if (mode !== 'subtract') hasContent = true;
  }
}

export function rebuildField(field, ops) {
  field.reset();
  applyOps(field, ops);
  finalizeField(field);
  field.update();
}

export function buildDebugPoints(field) {
  const size = field.size;
  const positions = [];
  const step = size > 56 ? 2 : 1;

  for (let z = step; z < size - step; z += step) {
    for (let y = step; y < size - step; y += step) {
      for (let x = step; x < size - step; x += step) {
        const idx = x + size * y + size * size * z;
        if (Math.abs(field.field[idx] - ISO) > 26) continue;
        positions.push((2 * x) / size - 1, (2 * y) / size - 1, (2 * z) / size - 1);
        if (positions.length > 60000) break;
      }
    }
  }

  const geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.Float32BufferAttribute(positions, 3));
  const points = new THREE.Points(
    geometry,
    new THREE.PointsMaterial({ color: 0x2f6df6, size: 0.012, transparent: true, opacity: 0.85 }),
  );
  points.userData.isDebugPoints = true;
  return points;
}
