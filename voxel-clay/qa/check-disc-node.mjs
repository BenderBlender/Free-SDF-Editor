// Цилиндр как примитив: прямое ядро, а не тело вращения по контуру.
//   1. Радиус и высота точные.
//   2. Это ТЕЛО, а не скорлупа: объём сходится с πR²h. Именно этот пункт
//      ловил старый баг — `lathe` с прямой образующей давал кольцо с дырой.
//   3. Фаска скругляет кромку: на самом торце радиус меньше, чем в середине.
//   4. Без фаски кромка острая.
//   5. Оболочка замкнута.
import * as THREE from 'three';
import { SparseBrickField } from '../src/sparse-field.js';
import { FIELD_HALF } from '../src/clay.js';

const TO_FIELD = FIELD_HALF;
const MATERIAL = new THREE.MeshBasicMaterial();
const RES = 128;

function build(ops, res = RES) {
  const field = new SparseBrickField(MATERIAL, { fullResolution: res });
  field.rebuild(ops, false, res, 'full');
  return field.bricks[0].field;
}

function vertices(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  const out = [];
  for (let i = 0; i < count; i += 1) out.push([pos.getX(i) * TO_FIELD, pos.getY(i) * TO_FIELD, pos.getZ(i) * TO_FIELD]);
  return out;
}

// Объём замкнутого меша: сумма смешанных произведений по треугольникам.
function volume(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  let v = 0;
  for (let i = 0; i < count; i += 3) {
    const ax = pos.getX(i); const ay = pos.getY(i); const az = pos.getZ(i);
    const bx = pos.getX(i + 1); const by = pos.getY(i + 1); const bz = pos.getZ(i + 1);
    const cx = pos.getX(i + 2); const cy = pos.getY(i + 2); const cz = pos.getZ(i + 2);
    v += (ax * (by * cz - bz * cy) - ay * (bx * cz - bz * cx) + az * (bx * cy - by * cx)) / 6;
  }
  return Math.abs(v) * TO_FIELD ** 3;
}

function openEdges(field) {
  const g = field.geometry;
  const pos = g.getAttribute('position');
  const count = Math.min(pos.count, g.drawRange.count);
  const ids = new Map();
  const vid = (i) => {
    const k = `${pos.getX(i).toFixed(4)},${pos.getY(i).toFixed(4)},${pos.getZ(i).toFixed(4)}`;
    let v = ids.get(k);
    if (v === undefined) { v = ids.size; ids.set(k, v); }
    return v;
  };
  const edges = new Map();
  for (let i = 0; i < count; i += 3) {
    const a = vid(i); const b = vid(i + 1); const c = vid(i + 2);
    for (const [p, q] of [[a, b], [b, c], [c, a]]) {
      const k = p < q ? `${p}|${q}` : `${q}|${p}`;
      edges.set(k, (edges.get(k) || 0) + 1);
    }
  }
  let open = 0;
  for (const v of edges.values()) if (v === 1) open += 1;
  return open;
}

const disc = (extra = {}) => ({
  id: 'disc', type: 'disc', mode: 'union', sign: 1, hardness: 0.6,
  strengthFactor: 1.05, blend: 0, frame: new THREE.Matrix4(),
  radius: 0.2, height: 0.3, bevel: 0, ...extra,
});

const results = [];
const check = (name, ok, detail) => {
  results.push({ name, ok, detail });
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
};

const R = 0.2;
const H = 0.3;

// --- 1. Размер -----------------------------------------------------------------
{
  const pts = vertices(build([disc()]));
  let maxR = 0;
  let minY = 9;
  let maxY = -9;
  for (const p of pts) {
    maxR = Math.max(maxR, Math.hypot(p[0], p[2]));
    minY = Math.min(minY, p[1]);
    maxY = Math.max(maxY, p[1]);
  }
  check('радиус и высота точные', Math.abs(maxR - R) < 0.012 && Math.abs((maxY - minY) - H) < 0.014,
    `радиус ${maxR.toFixed(4)} при ${R}, высота ${(maxY - minY).toFixed(4)} при ${H}`);
}

// --- 2. Тело, а не скорлупа ----------------------------------------------------
{
  const field = build([disc()]);
  const v = volume(field);
  const ideal = Math.PI * R * R * H;
  const ratio = v / ideal;
  check('это тело, а не скорлупа', ratio > 0.85 && ratio < 1.15,
    `объём ${v.toFixed(4)} против πR²h = ${ideal.toFixed(4)} (×${ratio.toFixed(2)})`);
}

// --- 3. Фаска скругляет кромку --------------------------------------------------
{
  // На торце (y ≈ +H/2) фаска обязана дать радиус меньше, чем в середине.
  const sharp = vertices(build([disc()]));
  const beveled = vertices(build([disc({ bevel: 0.06 })]));
  const topRadius = (pts) => {
    let r = 0;
    for (const p of pts) if (p[1] > H / 2 - 0.012) r = Math.max(r, Math.hypot(p[0], p[2]));
    return r;
  };
  const midRadius = (pts) => {
    let r = 0;
    for (const p of pts) if (Math.abs(p[1]) < 0.012) r = Math.max(r, Math.hypot(p[0], p[2]));
    return r;
  };
  const sharpTop = topRadius(sharp);
  const bevelTop = topRadius(beveled);
  const bevelMid = midRadius(beveled);
  check('фаска скругляет кромку', bevelTop < bevelMid - 0.03 && bevelTop < sharpTop - 0.03,
    `торец ${sharpTop.toFixed(3)} → ${bevelTop.toFixed(3)} при середине ${bevelMid.toFixed(3)}`);
}

// --- 4. Оболочка замкнута --------------------------------------------------------
{
  const open = openEdges(build([disc()]));
  check('оболочка замкнута', open === 0, `открытых рёбер ${open}`);
}

// --- 5. Вычитание режет ----------------------------------------------------------
// Шов — та же коробка в режиме subtract. Проверяем, что режим доходит до ядра.
{
  const block = {
    id: 'b', type: 'box', mode: 'union', sign: 1, hardness: 0.6,
    strengthFactor: 1.05, blend: 0, frame: new THREE.Matrix4(),
    size: { w: 0.4, h: 0.4, d: 0.4 }, radius: 0,
  };
  const seam = { ...block, id: 's', mode: 'subtract', sign: -1, size: { w: 0.6, h: 0.6, d: 0.04 } };
  const whole = volume(build([block]));
  const cut = volume(build([block, seam]));
  const removed = 1 - cut / whole;
  check('шов вырезает канавку', removed > 0.04 && removed < 0.2,
    `снято ${(removed * 100).toFixed(1)}% объёма (ожидалось ≈10%: полоса 0.04 из 0.4)`);
}

// --- 6. Фаска у коробки ----------------------------------------------------------
// Раньше `radius` у коробки игнорировался, и все плиты были остроугольными
// брусками. Меряем то, что видит глаз: на торце кромка отступает внутрь.
{
  const sharpBox = {
    id: 'bs', type: 'box', mode: 'union', sign: 1, hardness: 0.6,
    strengthFactor: 1.05, blend: 0, frame: new THREE.Matrix4(),
    size: { w: 0.4, h: 0.4, d: 0.4 }, radius: 0, bevel: 0,
  };
  const beveledBox = { ...sharpBox, id: 'bb', bevel: 0.05 };
  const topX = (pts) => {
    let m = 0;
    for (const p of pts) if (p[1] > 0.19) m = Math.max(m, Math.abs(p[0]));
    return m;
  };
  const sharpTop = topX(vertices(build([sharpBox])));
  const bevelTop = topX(vertices(build([beveledBox])));
  // Абсолютное ожидание здесь было бы враньём: полоса замера лежит на 0.01
  // ниже торца, а на скруглении радиус зависит от глубины. Сравниваем с
  // острой коробкой того же размера — разница и есть фаска.
  check('фаска у коробки срезает кромку', sharpTop > 0.18 && bevelTop < sharpTop - 0.015,
    `торец по X ${sharpTop.toFixed(3)} → ${bevelTop.toFixed(3)}, срезано ${(sharpTop - bevelTop).toFixed(3)} при фаске 0.05`);
}

const failed = results.filter((r) => !r.ok).length;
console.log(failed ? `DISC_FAIL ${failed}` : 'DISC_OK');
