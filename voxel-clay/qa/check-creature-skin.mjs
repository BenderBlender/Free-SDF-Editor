// Числовая приёмка автоскина: сначала оболочка и веса, потом поза на 60°.
// Запуск: node qa/check-creature-skin.mjs
import * as THREE from 'three';
import { TEMPLATES, POSE_PRESETS, normalizeSpec } from '../src/creature.js';
import {
  buildCreatureSkin, skinMetrics, posedMetrics, poseCreatureSkin, applyCreaturePose, resetCreatureSkin,
} from '../src/creature-skin.js';

let failures = 0;
const check = (name, ok, detail) => {
  console.log(`${ok ? 'OK  ' : 'FAIL'} ${name} — ${detail}`);
  if (!ok) failures += 1;
};

const spec = TEMPLATES.gibbon.make();
const skin = buildCreatureSkin(spec, { resolution: 112, blend: 0.018, smooth: 2, weld: Number(process.env.WELD || 0.00001) });
if (!skin) {
  check('скин построен', false, 'buildCreatureSkin вернул null');
  process.exit(1);
}
check('скин построен', true, `${skin.triangles} треугольников, ячейка ${skin.cell.toFixed(4)}`);

const rest = skinMetrics(skin);
check('оболочка замкнута', rest.open === 0, `${rest.open} открытых рёбер`);
check('треугольники не инвертированы', rest.inverted <= 10 && rest.volume > 0,
  `inverted ${rest.inverted}, sign(volume) ${Math.sign(rest.volume)}`);
check('нет NaN', rest.nan === 0, `${rest.nan} координат`);

const weights = skin.mesh.geometry.attributes.skinWeight.array;
const indices = skin.mesh.geometry.attributes.skinIndex.array;
let badWeights = 0;
let badIndices = 0;
for (let v = 0; v < weights.length / 4; v += 1) {
  const sum = weights[v * 4] + weights[v * 4 + 1] + weights[v * 4 + 2] + weights[v * 4 + 3];
  if (Math.abs(sum - 1) > 1e-4) badWeights += 1;
  for (let k = 0; k < 4; k += 1) if (indices[v * 4 + k] >= skin.bones.length) badIndices += 1;
}
check('веса нормализованы', badWeights === 0, `${badWeights} вершин с суммой ≠ 1`);
check('индексы костей в диапазоне', badIndices === 0, `${badIndices} выходов за пределы`);

// Радиус звена замеряем в средней трети, где нет стыка с соседними костями.
const partId = 'frontUpperL';
const pi = skin.partIndex.get(partId);
const node = spec.nodes.find((n) => n.id === partId);
const parent = spec.nodes.find((n) => n.id === node.parent);
const a = new THREE.Vector3(...parent.p);
const b = new THREE.Vector3(...node.p);
const axis = b.clone().sub(a);
const axisLength = axis.length();
axis.normalize();
const pos = skin.mesh.geometry.attributes.position.array;
const dom = skin.dominant;
const radii = [];
const closest = new THREE.Vector3();
for (let v = 0; v < dom.length; v += 1) {
  if (dom[v] !== pi) continue;
  const p = new THREE.Vector3().fromArray(pos, v * 3);
  const t = THREE.MathUtils.clamp(p.clone().sub(a).dot(axis) / axisLength, 0, 1);
  if (t < 0.3 || t > 0.7) continue;
  closest.copy(a).addScaledVector(axis, t * axisLength);
  radii.push(p.distanceTo(closest));
}
radii.sort((x, y) => x - y);
const median = radii[Math.floor(radii.length / 2)] ?? 0;
const target = (node.r + parent.r) / 2;
check('радиус звена сохранён', radii.length > 20 && Math.abs(median / target - 1) < 0.12,
  `медиана ${median.toFixed(4)} против ${target.toFixed(4)} (${radii.length} вершин)`);

poseCreatureSkin(skin, spec, 'frontUpperL', 60, [0, 0, 1]);
const posed = posedMetrics(skin);
check('поза 60°: оболочка не рвётся', posed.open === 0 && posed.inverted <= 100 && posed.nan === 0,
  `open ${posed.open}, inverted ${posed.inverted}, NaN ${posed.nan}`);
const drift = Math.abs(posed.volume / rest.volume - 1);
check('поза 60°: объём сохранён', drift < 0.05,
  `изменение ${(drift * 100).toFixed(2)}%`);
resetCreatureSkin(skin);
const reset = posedMetrics(skin);
check('возврат в исходную позу', Math.abs(reset.volume / rest.volume - 1) < 1e-4,
  `изменение ${(Math.abs(reset.volume / rest.volume - 1) * 100).toFixed(4)}%`);

// Поза — часть документа: preset должен переживать normalizeSpec и давать
// замкнутую оболочку, а не только двигать один ползунок в интерфейсе.
const posedSpec = normalizeSpec({ ...spec, pose: POSE_PRESETS.gibbon.pose });
const posedSkin = buildCreatureSkin(posedSpec, { resolution: 112, blend: 0.018, smooth: 2, weld: 1e-5 });
applyCreaturePose(posedSkin, posedSpec);
const presetMetrics = posedMetrics(posedSkin);
const presetDrift = Math.abs(presetMetrics.volume / rest.volume - 1);
check('поза из документа', Object.keys(posedSpec.pose).length === 9
  && presetMetrics.open === 0 && presetMetrics.nan === 0 && presetDrift < 0.08,
  `${Object.keys(posedSpec.pose).length} суставов, открытых ${presetMetrics.open}, объём ${(presetDrift * 100).toFixed(2)}%`);

console.log(failures ? `FAILURES ${failures}` : 'CREATURE_SKIN_OK');
process.exit(failures ? 1 : 0);
